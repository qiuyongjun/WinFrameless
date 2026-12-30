#include <winframeless.h>
#include <winframeless_titlebar.h>

#include <QAbstractButton>
#include <QApplication>
#include <QColor>
#include <QDialog>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMargins>
#include <QPointer>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QThread>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#include <cstdio>

#ifdef Q_OS_WIN
#include <Windows.h>
#include <windowsx.h>
#endif

namespace {

#ifdef Q_OS_WIN
int g_failures = 0;

void check(const char *name, long actual, long expected)
{
    const bool ok = (actual == expected);
    std::printf("%s  %-24s actual=%ld expected=%ld\n",
                ok ? "PASS" : "FAIL", name, actual, expected);
    if (!ok)
        ++g_failures;
}

// 轮询等待状态变化，替代固定 sleep：CI 慢机上固定等待是偶发失败的主要来源。
template <typename Predicate>
bool spinUntil(Predicate predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (predicate())
            return true;
        QThread::msleep(10);
    }
    QCoreApplication::processEvents();
    return predicate();
}

// 只用于"不应发生"的负向断言：给排队的事件一个处理窗口，不依赖具体耗时。
void processEventsFor(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(5);
    }
}

// 模拟第三方组件在本库之后挂接窗口过程：转发给此前的过程并计数，
// 用于验证共存（无回调环）与卸载（不覆盖第三方过程）。
long g_foreignWndProcCalls = 0;
WNDPROC g_foreignOldWndProc = nullptr;

LRESULT CALLBACK foreignWindowProc(HWND hwnd, UINT message, WPARAM wParam,
                                   LPARAM lParam)
{
    ++g_foreignWndProcCalls;
    return CallWindowProcW(g_foreignOldWndProc, hwnd, message, wParam, lParam);
}

LPARAM screenLParam(QWidget *window, const QPoint &logicalPos)
{
    const qreal dpr = window->devicePixelRatioF();
    POINT pt = { qRound(logicalPos.x() * dpr), qRound(logicalPos.y() * dpr) };
    ClientToScreen(reinterpret_cast<HWND>(window->winId()), &pt);
    return MAKELPARAM(pt.x, pt.y);
}

long hitTest(QWidget *window, const QPoint &logicalPos)
{
    return static_cast<long>(SendMessage(reinterpret_cast<HWND>(window->winId()),
                                         WM_NCHITTEST, 0,
                                         screenLParam(window, logicalPos)));
}

// 客户区消息的 lParam：窗口持有捕获时鼠标消息按客户区投递，坐标是客户区物理像素。
LPARAM clientLParam(QWidget *window, const QPoint &logicalPos)
{
    const qreal dpr = window->devicePixelRatioF();
    return MAKELPARAM(qRound(logicalPos.x() * dpr), qRound(logicalPos.y() * dpr));
}

// 物理坐标直传：绕开逻辑坐标 → 物理像素的换算，专门覆盖客户区最外圈像素。
// 200% 缩放下右侧/底部最后一个物理像素除以 DPR 恰为 .5，换算取整错误会让它
// 落到窗口外；这类回归只有直接按物理像素发送 WM_NCHITTEST 才能稳定复现。
long hitTestPhysical(QWidget *window, const QPoint &physicalClientPos)
{
    POINT pt = { physicalClientPos.x(), physicalClientPos.y() };
    ClientToScreen(reinterpret_cast<HWND>(window->winId()), &pt);
    return static_cast<long>(SendMessage(reinterpret_cast<HWND>(window->winId()),
                                         WM_NCHITTEST, 0,
                                         MAKELPARAM(pt.x, pt.y)));
}

bool isResizeHit(long hit)
{
    return hit >= HTLEFT && hit <= HTBOTTOMRIGHT;
}

// 按客户区实际超出工作区的距离逐边验证，四边不一定对称。
void checkMaximizedMargins(QWidget *window, const QMargins &base)
{
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    RECT client = {};
    POINT origin = {};
    if (!IsZoomed(hwnd) || !GetMonitorInfoW(monitor, &info)
            || !GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &origin)) {
        check("maximized client geometry available", 0, 1);
        return;
    }

    const RECT &work = info.rcWork;
    const qreal dpr = window->devicePixelRatioF();
    const QMargins extra = window->contentsMargins() - base;
    check("maximized left compensation", extra.left(),
          qRound(qMax(0L, work.left - origin.x) / dpr));
    check("maximized top compensation", extra.top(),
          qRound(qMax(0L, work.top - origin.y) / dpr));
    check("maximized right compensation", extra.right(),
          qRound(qMax(0L, origin.x + client.right - work.right) / dpr));
    check("maximized bottom compensation", extra.bottom(),
          qRound(qMax(0L, origin.y + client.bottom - work.bottom) / dpr));
}

void checkPhysicalEdges(QWidget *window)
{
    RECT client = {0, 0, 0, 0};
    GetClientRect(reinterpret_cast<HWND>(window->winId()), &client);
    const int w = client.right - client.left;
    const int h = client.bottom - client.top;
    const int midX = w / 2;
    const int midY = h / 2;

    // 四边各取客户区最外一列/行的物理像素：右侧与底部是取整错误的触发点。
    check("physical left edge", hitTestPhysical(window, QPoint(0, midY)), HTLEFT);
    check("physical right edge", hitTestPhysical(window, QPoint(w - 1, midY)), HTRIGHT);
    check("physical top edge", hitTestPhysical(window, QPoint(midX, 0)), HTTOP);
    check("physical bottom edge", hitTestPhysical(window, QPoint(midX, h - 1)), HTBOTTOM);
    check("physical top-left corner", hitTestPhysical(window, QPoint(0, 0)), HTTOPLEFT);
    check("physical top-right corner",
          hitTestPhysical(window, QPoint(w - 1, 0)), HTTOPRIGHT);
    check("physical bottom-left corner",
          hitTestPhysical(window, QPoint(0, h - 1)), HTBOTTOMLEFT);
    check("physical bottom-right corner",
          hitTestPhysical(window, QPoint(w - 1, h - 1)), HTBOTTOMRIGHT);

    // 窗口外的物理坐标（负值与越界值）不得命中缩放，边界外不能拖动缩放。
    check("physical negative x",
          isResizeHit(hitTestPhysical(window, QPoint(-1, midY))) ? 1 : 0, 0);
    check("physical negative y",
          isResizeHit(hitTestPhysical(window, QPoint(midX, -1))) ? 1 : 0, 0);
    check("physical beyond right",
          isResizeHit(hitTestPhysical(window, QPoint(w, midY))) ? 1 : 0, 0);
    check("physical beyond bottom",
          isResizeHit(hitTestPhysical(window, QPoint(midX, h))) ? 1 : 0, 0);
}
#endif

} // namespace

#ifdef Q_OS_WIN
namespace {

// 功能场景按入口拆分：每个场景创建自己的窗口并在结束时销毁，
// 失败只通过 g_failures 汇总，场景之间不共享状态。

void runHitTestingScenario()
{
    QWidget window;
    window.setWindowFlags(window.windowFlags() | Qt::Window | Qt::FramelessWindowHint);
    window.resize(460, 420);

    auto *titleBar = new QWidget(&window);
    titleBar->setFixedHeight(32);
    auto *title = new QLabel("Title", titleBar);
    // 允许选字/点链接的标签必须保持交互，不能被自动拖动吞成 HTCAPTION。
    auto *selectableLabel = new QLabel("Select", titleBar);
    selectableLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *linkLabel = new QLabel("<a href=\"#\">link</a>", titleBar);
    linkLabel->setTextFormat(Qt::RichText);
    linkLabel->setTextInteractionFlags(Qt::LinksAccessibleByMouse);
    // QLabel 包裹输入控件（带外框的搜索框写法）：点击必须交给输入框。
    auto *inputFrame = new QLabel(titleBar);
    auto *lineEdit = new QLineEdit(inputFrame);
    lineEdit->setFixedSize(72, 24);
    auto *inputLayout = new QHBoxLayout(inputFrame);
    inputLayout->setContentsMargins(0, 0, 0, 0);
    inputLayout->addWidget(lineEdit);
    auto *minButton = new QPushButton("-", titleBar);
    auto *maxButton = new QPushButton("[]", titleBar);
    minButton->setFixedSize(28, 28);
    maxButton->setFixedSize(28, 28);

    auto *barLayout = new QHBoxLayout(titleBar);
    barLayout->setContentsMargins(10, 0, 4, 0);
    barLayout->setSpacing(0);
    barLayout->addWidget(title);
    barLayout->addWidget(selectableLabel);
    barLayout->addWidget(linkLabel);
    barLayout->addStretch();
    barLayout->addWidget(inputFrame);
    barLayout->addWidget(minButton);
    barLayout->addWidget(maxButton);

    auto *layout = new QVBoxLayout(&window);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(titleBar);
    layout->addStretch();

    winframeless::FramelessWindow helper(&window);
    helper.attach(titleBar, maxButton);
    QObject::connect(maxButton, &QPushButton::clicked,
                     &helper, &winframeless::FramelessWindow::toggleMaximized);

    int hoverEvents = 0;
    bool hovered = false;
    QObject::connect(&helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                     [&hoverEvents, &hovered](bool inside) {
        ++hoverEvents;
        hovered = inside;
    });

    window.show();
    spinUntil([&window]() { return window.internalWinId() != 0; });

    const HWND hwnd = reinterpret_cast<HWND>(window.winId());
    RECT clientRect = {0, 0, 0, 0};
    RECT windowRect = {0, 0, 0, 0};
    GetClientRect(hwnd, &clientRect);
    GetWindowRect(hwnd, &windowRect);
    check("client equals window",
          (clientRect.right - clientRect.left == windowRect.right - windowRect.left
           && clientRect.bottom - clientRect.top == windowRect.bottom - windowRect.top) ? 1 : 0,
          1);
    check("platform supported", winframeless::FramelessWindow::isSupported() ? 1 : 0, 1);

    const QPoint labelPos = title->mapTo(&window, title->rect().center());
    const QPoint minPos = minButton->mapTo(&window, minButton->rect().center());
    const QPoint maxPos = maxButton->mapTo(&window, maxButton->rect().center());

    check("title bar caption", hitTest(&window, QPoint(200, 16)), HTCAPTION);
    check("label auto drag", hitTest(&window, labelPos), HTCAPTION);

    // 自动拖动开关：关闭后纯展示标签回到普通客户区，标题栏空白区仍可拖动。
    check("auto drag getter default", helper.autoDetectDragWidgets() ? 1 : 0, 1);
    helper.setAutoDetectDragWidgets(false);
    check("auto drag getter off", helper.autoDetectDragWidgets() ? 0 : 1, 1);
    check("auto drag off label", hitTest(&window, labelPos), HTCLIENT);
    check("auto drag off blank caption", hitTest(&window, QPoint(200, 16)), HTCAPTION);
    helper.setAutoDetectDragWidgets(true);
    check("auto drag on label", hitTest(&window, labelPos), HTCAPTION);

    const QPoint selectablePos =
            selectableLabel->mapTo(&window, selectableLabel->rect().center());
    const QPoint linkPos = linkLabel->mapTo(&window, linkLabel->rect().center());
    check("selectable label interactive", hitTest(&window, selectablePos), HTCLIENT);
    check("link label interactive", hitTest(&window, linkPos), HTCLIENT);
    const QPoint inputPos = lineEdit->mapTo(&window, lineEdit->rect().center());
    check("label wrapped input interactive", hitTest(&window, inputPos), HTCLIENT);

    check("minimize button", hitTest(&window, minPos), HTCLIENT);
    check("maximize button", hitTest(&window, maxPos), HTMAXBUTTON);
    check("client area", hitTest(&window, QPoint(230, 210)), HTCLIENT);
    check("left resize edge", hitTest(&window, QPoint(2, 210)), HTLEFT);

    // 客户区最外圈按物理像素逐一断言：覆盖八方向缩放，并覆盖 200% 缩放下
    // "最后一个物理像素被四舍五入到窗口外"的取整回归。
    checkPhysicalEdges(&window);

    // 命中区宽度：0 会被钳到 1；宽度 1 时只有最外一列仍是缩放区。
    helper.setResizeBorderWidth(0);
    check("border width clamps", helper.resizeBorderWidth(), 1);
    check("border width 1 outer edge", hitTest(&window, QPoint(0, 210)), HTLEFT);
    check("border width 1 inner edge", hitTest(&window, QPoint(1, 210)), HTCLIENT);
    helper.setResizeBorderWidth(4);
    check("border width restored", hitTest(&window, QPoint(2, 210)), HTLEFT);

    // Aero 开关即时生效：关闭后窗口失去最大化语义，最大化按钮退回可点击区域。
    helper.setAeroEnabled(false);
    check("aero off drops max hit", hitTest(&window, maxPos), HTCLIENT);
    helper.setAeroEnabled(true);
    check("aero on restores max hit", hitTest(&window, maxPos), HTMAXBUTTON);

    // 隐藏的标题栏不得再参与 HTCAPTION 命中，否则会吞掉该区域内容控件的点击。
    titleBar->hide();
    check("hidden title bar not caption", hitTest(&window, QPoint(200, 16)), HTCLIENT);
    titleBar->show();

    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, maxPos));
    check("hover enter signal", hoverEvents, 1);
    check("hover enter state", hovered ? 1 : 0, 1);

    // 指针直接移出窗口时系统只投递 WM_NCMOUSELEAVE（需 TrackMouseEvent 登记），
    // 高亮必须随之清除，不能残留到下一次进入。
    SendMessage(hwnd, WM_NCMOUSELEAVE, 0, 0);
    check("nc leave clears hover", hovered ? 1 : 0, 0);
    check("nc leave emits signal", hoverEvents, 2);

    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, maxPos));
    check("hover re-enter signal", hoverEvents, 3);

    SendMessage(hwnd, WM_MOUSEMOVE, 0, 0);
    check("hover leave signal", hoverEvents, 4);
    check("hover leave state", hovered ? 1 : 0, 0);

    // 代码路径隐藏窗口时系统不会投递 WM_NCMOUSELEAVE，库须自行复位悬停，
    // 否则重新显示后高亮会残留到下一次鼠标移动。
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, maxPos));
    check("hover before window hide", hoverEvents, 5);
    window.hide();
    check("window hide clears hover", hovered ? 1 : 0, 0);
    check("window hide emits signal", hoverEvents, 6);
    window.show();
    spinUntil([&window]() { return window.isVisible(); });

    // 第三方在本库之后挂接窗口过程：再次 apply() 不得把调用链变成
    // "本库→第三方→本库"（旧链式实现会在这里栈溢出），命中测试仍须正常。
    g_foreignWndProcCalls = 0;
    g_foreignOldWndProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                                  reinterpret_cast<LONG_PTR>(&foreignWindowProc)));
    helper.apply();
    SendMessage(hwnd, WM_APP + 1, 0, 0); // 未处理消息会走完整链路
    check("foreign hook coexists", g_foreignWndProcCalls > 0 ? 1 : 0, 1);
    check("hit test through foreign hook",
          hitTest(&window, QPoint(200, 16)), HTCAPTION);
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                      reinterpret_cast<LONG_PTR>(g_foreignOldWndProc));
    g_foreignOldWndProc = nullptr;

    // 点击最大化按钮（helper 把 NC 消息转成按钮点击）
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, maxPos));
    SendMessage(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(&window, maxPos));
    SendMessage(hwnd, WM_NCLBUTTONUP, HTMAXBUTTON, screenLParam(&window, maxPos));
    spinUntil([&hwnd]() { return IsZoomed(hwnd) != FALSE; });
    check("maximize by click", IsZoomed(hwnd) ? 1 : 0, 1);

    SendMessage(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([&hwnd]() { return IsZoomed(hwnd) == FALSE; });
    check("restore after click", IsZoomed(hwnd) ? 1 : 0, 0);

    SendMessage(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    spinUntil([&hwnd]() { return IsZoomed(hwnd) != FALSE; });
    check("maximize", IsZoomed(hwnd) ? 1 : 0, 1);

    SendMessage(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([&hwnd]() { return IsZoomed(hwnd) == FALSE; });
    check("restore", IsZoomed(hwnd) ? 1 : 0, 0);

    // 双击最大化按钮：第二次按下被 WM_NCLBUTTONDBLCLK 取代，随后的抬起不能
    // 再触发一次点击，否则会"最大化又还原"。
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, maxPos));
    SendMessage(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(&window, maxPos));
    SendMessage(hwnd, WM_NCLBUTTONUP, HTMAXBUTTON, screenLParam(&window, maxPos));
    SendMessage(hwnd, WM_NCLBUTTONDBLCLK, HTMAXBUTTON, screenLParam(&window, maxPos));
    SendMessage(hwnd, WM_NCLBUTTONUP, HTMAXBUTTON, screenLParam(&window, maxPos));
    spinUntil([&hwnd]() { return IsZoomed(hwnd) != FALSE; });
    check("double click toggles once", IsZoomed(hwnd) ? 1 : 0, 1);

    SendMessage(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([&hwnd]() { return IsZoomed(hwnd) == FALSE; });
    check("restore after double click", IsZoomed(hwnd) ? 1 : 0, 0);

    // 按下最大化按钮后移到按钮外再松手：不得触发最大化，按钮不能停在按下态。
    // 该路径依赖 helper 自己建立鼠标捕获，否则抬起消息根本到不了窗口。
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, maxPos));
    SendMessage(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(&window, maxPos));
    check("press captures mouse", GetCapture() == hwnd ? 1 : 0, 1);
    check("press sets down", maxButton->isDown() ? 1 : 0, 1);

    const QPoint awayPos(60, 16); // 标题栏左侧：仍在窗口内，但不在按钮上
    SendMessage(hwnd, WM_MOUSEMOVE, 0, clientLParam(&window, awayPos));
    check("drag off clears hover", hovered ? 1 : 0, 0);

    SendMessage(hwnd, WM_LBUTTONUP, 0, clientLParam(&window, awayPos));
    // 负向断言：给可能被错误排队的 click 一个处理窗口。
    processEventsFor(100);
    check("release off no maximize", IsZoomed(hwnd) ? 1 : 0, 0);
    check("release off clears down", maxButton->isDown() ? 1 : 0, 0);
    check("release off drops capture", GetCapture() == nullptr ? 1 : 0, 1);

    // 最大化状态下关闭可缩放：必须先还原，否则最大化按钮成为死键。
    SendMessage(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    spinUntil([&hwnd]() { return IsZoomed(hwnd) != FALSE; });
    check("maximize before resize off", IsZoomed(hwnd) ? 1 : 0, 1);
    checkMaximizedMargins(&window, QMargins());

    helper.setResizable(false);
    spinUntil([&]() {
        return IsZoomed(hwnd) == FALSE && window.contentsMargins() == QMargins();
    });
    check("restore on resize off", IsZoomed(hwnd) ? 1 : 0, 0);
    check("margins restored", window.contentsMargins() == QMargins() ? 1 : 0, 1);

    // 绕过 helper 直接改边距：最大化补偿必须叠加在当前值之上，还原时以它为基线。
    // 先恢复可缩放：确保下面的最大化验证的是能力开启状态下的正常路径
    //（直接 SC_MAXIMIZE 并不受 WS_MAXIMIZEBOX 门控，无法代表"能否最大化"）。
    helper.setResizable(true);
    const QMargins baseMargins(5, 6, 7, 8);
    window.setContentsMargins(baseMargins);
    SendMessage(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    const bool externalMarginsZoomed =
            spinUntil([&hwnd]() { return IsZoomed(hwnd) != FALSE; });
    check("external margins maximize applied", externalMarginsZoomed ? 1 : 0, 1);

    checkMaximizedMargins(&window, baseMargins);

    SendMessage(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([&]() { return !IsZoomed(hwnd) && window.contentsMargins() == baseMargins; });
    check("external margins restore normal", IsZoomed(hwnd) ? 0 : 1, 1);
    check("external margins adopted", window.contentsMargins() == baseMargins ? 1 : 0, 1);

    // 按下后直接销毁按钮，不再投递松手或移出消息，捕获和高亮必须同步解除。
    layout->activate();
    const QPoint pressPos = maxButton->mapTo(&window, maxButton->rect().center());
    SendMessage(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(&window, pressPos));
    check("capture before button deletion", GetCapture() == hwnd ? 1 : 0, 1);
    check("hover before button deletion", hovered ? 1 : 0, 1);
    delete maxButton;
    check("deleted button drops capture", GetCapture() == hwnd ? 1 : 0, 0);
    check("deleted button clears hover", hovered ? 1 : 0, 0);
}

// 遮罩与标题栏同级，只有允许鼠标穿透时才能命中其下方的拖动区和按钮。
void runOverlayScenario()
{
    QWidget window;
    window.resize(320, 180);
    auto *helper = winframeless::FramelessWindow::install(&window);
    QWidget bar(&window);
    bar.setGeometry(10, 8, 300, 32);
    QPushButton button(&bar);
    button.setGeometry(244, 0, 46, 32);
    QLabel glyph(QStringLiteral("+"), &button);
    glyph.setGeometry(button.rect());
    helper->attach(&bar, &button);
    QWidget overlay(&window);
    overlay.setGeometry(bar.geometry());
    window.show();
    spinUntil([&window]() { return window.internalWinId() != 0; });

    const QPoint dragPos = bar.mapTo(&window, bar.rect().center());
    const QPoint buttonPos = glyph.mapTo(&window, glyph.rect().center());
    check("overlay blocks drag", hitTest(&window, dragPos), HTCLIENT);
    check("overlay blocks maximize", hitTest(&window, buttonPos), HTCLIENT);

    overlay.setAttribute(Qt::WA_TransparentForMouseEvents);
    check("transparent overlay permits drag", hitTest(&window, dragPos), HTCAPTION);
    check("button child permits maximize", hitTest(&window, buttonPos), HTMAXBUTTON);

    int clicks = 0;
    QObject::connect(&button, &QPushButton::clicked, &window, [&clicks]() { ++clicks; });
    const HWND hwnd = reinterpret_cast<HWND>(window.winId());
    SendMessage(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(&window, buttonPos));
    check("press through overlay", button.isDown() ? 1 : 0, 1);
    overlay.setAttribute(Qt::WA_TransparentForMouseEvents, false);
    SendMessage(hwnd, WM_LBUTTONUP, 0, clientLParam(&window, buttonPos));
    QCoreApplication::sendPostedEvents(&button, QEvent::MetaCall);
    check("covered release drops click", clicks, 0);
    check("covered release clears down", button.isDown() ? 1 : 0, 0);

    // 松手时遮罩出现，接入方在悬停结束的回调里同步卸载 helper。
    overlay.hide();
    QPointer<winframeless::FramelessWindow> guard(helper);
    QObject::connect(helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                     &window, [helper](bool hovered) {
        if (!hovered)
            delete helper;
    });
    SendMessage(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(&window, buttonPos));
    check("capture before callback", GetCapture() == hwnd ? 1 : 0, 1);
    overlay.show();
    SendMessage(hwnd, WM_LBUTTONUP, 0, clientLParam(&window, buttonPos));
    check("helper deleted on release", guard.isNull() ? 1 : 0, 1);
    check("callback releases capture", GetCapture() == hwnd ? 1 : 0, 0);
    check("callback clears down", button.isDown() ? 1 : 0, 0);
}

// 单独销毁内置按钮后，标题栏仍然会收到窗口状态和设置变化。
void runBuiltInButtonDeletionScenario()
{
    QWidget window;
    window.resize(320, 180);
    auto *helper = winframeless::FramelessWindow::install(&window);
    winframeless::TitleBar bar(&window);
    bar.resize(window.width(), bar.height());
    helper->attach(&bar);
    window.show();
    QCoreApplication::processEvents();

    QWidget *button = bar.maximizeButton();
    const QPoint pos = button->mapTo(&window, button->rect().center());
    const HWND hwnd = reinterpret_cast<HWND>(window.winId());
    SendMessage(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(&window, pos));
    check("built-in button initially hovered", bar.isMaximizeButtonHovered() ? 1 : 0, 1);
    delete button;
    check("built-in button cleared", bar.maximizeButton() == nullptr ? 1 : 0, 1);
    check("built-in hover reset", bar.isMaximizeButtonHovered() ? 1 : 0, 0);
    check("built-in capture reset", GetCapture() == hwnd ? 1 : 0, 0);
    helper->setResizable(false);
    helper->setResizable(true);
    check("deleted button stays unavailable", bar.isMaximizeEnabled() ? 1 : 0, 0);

    // 最小化/关闭按钮与最大化按钮采用同样的销毁防护：单独删除后
    // 可见性接口不得悬空访问，getter 返回 nullptr。
    delete bar.minimizeButton();
    delete bar.closeButton();
    check("built-in min cleared", bar.minimizeButton() == nullptr ? 1 : 0, 1);
    check("built-in close cleared", bar.closeButton() == nullptr ? 1 : 0, 1);
    bar.setMinimizeButtonVisible(false);
    bar.setCloseButtonVisible(false);
    check("deleted buttons setters survive",
          (bar.minimizeButton() == nullptr && bar.closeButton() == nullptr) ? 1 : 0, 1);
}

// 同一标签修改文本或切换解析格式后，命中结果必须同步变化。
void runLabelChangeScenario()
{
    QWidget window;
    window.resize(320, 180);
    auto *helper = winframeless::FramelessWindow::install(&window);
    QWidget bar(&window);
    bar.setGeometry(0, 0, 320, 32);
    QLabel label(&bar);
    label.setGeometry(bar.rect());
    label.setTextInteractionFlags(Qt::LinksAccessibleByMouse);
    label.setTextFormat(Qt::RichText);
    label.setText(QStringLiteral("<a href='#'>link</a>"));
    helper->attach(&bar);
    window.show();
    spinUntil([&window]() { return window.internalWinId() != 0; });

    const QPoint pos = label.mapTo(&window, label.rect().center());
    check("HTML link interactive", hitTest(&window, pos), HTCLIENT);
    label.setTextFormat(Qt::PlainText);
    check("HTML as plain text draggable", hitTest(&window, pos), HTCAPTION);
    label.setTextFormat(Qt::RichText);
    check("HTML link restored", hitTest(&window, pos), HTCLIENT);
    label.setText(QStringLiteral("<b>text</b>"));
    check("HTML link removed", hitTest(&window, pos), HTCAPTION);
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    label.setText(QStringLiteral("[link](https://example.com)"));
    check("Markdown as HTML draggable", hitTest(&window, pos), HTCAPTION);
    label.setTextFormat(Qt::MarkdownText);
    check("Markdown link recognized", hitTest(&window, pos), HTCLIENT);
    label.setText(QStringLiteral("**text**"));
    check("Markdown link removed", hitTest(&window, pos), HTCAPTION);
#endif
}

void runMarkdownLabelScenario()
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    // Markdown 标题标签：含链接的必须保持可点击（不能被 HTCAPTION 吞掉），
    // 不含链接的仍参与自动拖动。QLabel 内部按 setMarkdown 渲染，链接检测
    // 必须走同一解析入口才能与渲染结果一致。
    QWidget window;
    window.setWindowFlags(window.windowFlags() | Qt::Window | Qt::FramelessWindowHint);
    window.resize(460, 200);

    auto *titleBar = new QWidget(&window);
    titleBar->setFixedHeight(32);
    auto *linkLabel = new QLabel(QString::fromUtf8("[帮助](https://example.com)"), titleBar);
    linkLabel->setTextFormat(Qt::MarkdownText);
    linkLabel->setTextInteractionFlags(Qt::LinksAccessibleByMouse);
    auto *plainLabel = new QLabel(QStringLiteral("plain *text*"), titleBar);
    plainLabel->setTextFormat(Qt::MarkdownText);

    auto *barLayout = new QHBoxLayout(titleBar);
    barLayout->setContentsMargins(10, 0, 10, 0);
    barLayout->setSpacing(20);
    barLayout->addWidget(linkLabel);
    barLayout->addWidget(plainLabel);
    barLayout->addStretch();

    auto *layout = new QVBoxLayout(&window);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(titleBar);
    layout->addStretch();

    winframeless::FramelessWindow helper(&window);
    helper.attach(titleBar);

    window.show();
    spinUntil([&window]() { return window.internalWinId() != 0; });

    const QPoint linkPos = linkLabel->mapTo(&window, linkLabel->rect().center());
    const QPoint plainPos = plainLabel->mapTo(&window, plainLabel->rect().center());
    check("markdown link interactive", hitTest(&window, linkPos), HTCLIENT);
    check("markdown plain auto drag", hitTest(&window, plainPos), HTCAPTION);
#endif
}

void runInstallLifecycleScenario(QApplication &app)
{
    // install()：自设窗口标志、重复调用幂等、随 owner 一起销毁。
    // helper 作为 owner 的子对象，删除窗口时必须能安全摘掉窗口过程与事件过滤器。
    QWidget *installedWindow = new QWidget;
    auto *installed = winframeless::FramelessWindow::install(installedWindow);
    check("install returns helper", installed != nullptr ? 1 : 0, 1);
    check("install sets frameless",
          (installedWindow->windowFlags() & Qt::FramelessWindowHint) ? 1 : 0, 1);
    check("install makes top level", installedWindow->isWindow() ? 1 : 0, 1);
    check("install keeps system menu",
          (installedWindow->windowFlags() & Qt::WindowSystemMenuHint) ? 1 : 0, 1);
    check("install is idempotent",
          winframeless::FramelessWindow::install(installedWindow) == installed ? 1 : 0, 1);

    installedWindow->resize(200, 160);
    installedWindow->show();
    spinUntil([&installedWindow]() { return installedWindow->internalWinId() != 0; });
    check("installed window is native",
          installedWindow->internalWinId() != 0 ? 1 : 0, 1);

    // helper 由 owner 持有：删除窗口后必须同步销毁，不能留下悬空的窗口过程。
    QPointer<winframeless::FramelessWindow> installedGuard(installed);
    delete installedWindow;
    app.processEvents();
    check("install lifetime drops helper", installedGuard.isNull() ? 1 : 0, 1);

    // 卸载只摘除本库的登记：第三方在本库之后挂接的窗口过程必须保持有效
    //（旧实现会把窗口过程直接覆盖回安装时记录的值，第三方钩子被静默丢弃）。
    QWidget *foreignWindow = new QWidget;
    foreignWindow->setWindowFlags(foreignWindow->windowFlags() | Qt::Window
                                  | Qt::FramelessWindowHint);
    auto *foreignHelper = winframeless::FramelessWindow::install(foreignWindow);
    check("foreign window helper installed", foreignHelper != nullptr ? 1 : 0, 1);
    foreignWindow->resize(240, 160);
    foreignWindow->show();
    spinUntil([foreignWindow]() { return foreignWindow->internalWinId() != 0; });
    const HWND foreignHwnd = reinterpret_cast<HWND>(foreignWindow->winId());
    g_foreignWndProcCalls = 0;
    g_foreignOldWndProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(foreignHwnd, GWLP_WNDPROC,
                                  reinterpret_cast<LONG_PTR>(&foreignWindowProc)));
    delete foreignHelper;
    app.processEvents();
    SendMessage(foreignHwnd, WM_APP + 1, 0, 0);
    check("uninstall keeps foreign hook", g_foreignWndProcCalls > 0 ? 1 : 0, 1);
    SetWindowLongPtrW(foreignHwnd, GWLP_WNDPROC,
                      reinterpret_cast<LONG_PTR>(g_foreignOldWndProc));
    g_foreignOldWndProc = nullptr;
    delete foreignWindow;
    app.processEvents();

    // Qt 重建原生句柄后必须在新句柄上重新挂接子类，
    // 否则原生样式与命中测试全部失效。
    QWidget *recreateWindow = new QWidget;
    recreateWindow->setWindowFlags(recreateWindow->windowFlags() | Qt::Window
                                   | Qt::FramelessWindowHint);
    auto *recreateHelper = winframeless::FramelessWindow::install(recreateWindow);
    auto *recreateBar = new QWidget(recreateWindow);
    recreateBar->setFixedHeight(32);
    auto *recreateMax = new QPushButton(recreateBar);
    recreateMax->setFixedSize(28, 28);
    auto *recreateBarLayout = new QHBoxLayout(recreateBar);
    recreateBarLayout->setContentsMargins(0, 0, 0, 0);
    recreateBarLayout->addStretch();
    recreateBarLayout->addWidget(recreateMax);
    auto *recreateLayout = new QVBoxLayout(recreateWindow);
    recreateLayout->setContentsMargins(0, 0, 0, 0);
    recreateLayout->addWidget(recreateBar);
    recreateLayout->addStretch();
    recreateHelper->attach(recreateBar, recreateMax);
    recreateWindow->resize(240, 160);
    recreateWindow->show();
    spinUntil([recreateWindow]() { return recreateWindow->internalWinId() != 0; });
    const WId firstWinId = recreateWindow->internalWinId();
    QPoint recreateMaxPos =
            recreateMax->mapTo(recreateWindow, recreateMax->rect().center());
    check("max hit before rebuild", hitTest(recreateWindow, recreateMaxPos), HTMAXBUTTON);

    // 通过"降为子控件→恢复顶层窗口"强制 Qt 销毁并重建原生句柄
    //（WinIdChange 重建路径）；新句柄上必须重新挂接子类，命中测试才能继续生效。
    QWidget recreateHost;
    recreateHost.setWindowFlags(recreateHost.windowFlags() | Qt::Window);
    recreateHost.show();
    spinUntil([&recreateHost]() { return recreateHost.internalWinId() != 0; });
    recreateWindow->setParent(&recreateHost);
    recreateWindow->setParent(nullptr, Qt::Window | Qt::FramelessWindowHint
                              | Qt::WindowSystemMenuHint);
    recreateWindow->show();
    spinUntil([recreateWindow, firstWinId]() {
        return recreateWindow->internalWinId() != 0
                && recreateWindow->internalWinId() != firstWinId;
    });
    const WId rebuiltWinId = recreateWindow->internalWinId();
    check("native handle rebuilt", rebuiltWinId != firstWinId ? 1 : 0, 1);
    recreateMaxPos = recreateMax->mapTo(recreateWindow, recreateMax->rect().center());
    check("hook reattached after rebuild",
          hitTest(recreateWindow, recreateMaxPos), HTMAXBUTTON);
    delete recreateWindow;
    app.processEvents();
}

void runFullscreenScenario(QApplication &app)
{
    // 全屏：客户区等于整屏，最大化补偿必须清零；退出全屏后补偿逻辑仍能恢复。
    QWidget *fullscreenWindow = new QWidget;
    fullscreenWindow->setWindowFlags(fullscreenWindow->windowFlags() | Qt::Window
                                     | Qt::FramelessWindowHint);
    auto *fullscreenHelper = winframeless::FramelessWindow::install(fullscreenWindow);
    check("fullscreen helper installed", fullscreenHelper != nullptr ? 1 : 0, 1);
    fullscreenWindow->resize(240, 160);
    fullscreenWindow->show();
    spinUntil([fullscreenWindow]() { return fullscreenWindow->internalWinId() != 0; });

    SendMessage(reinterpret_cast<HWND>(fullscreenWindow->winId()),
                WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    spinUntil([fullscreenWindow]() {
        return IsZoomed(reinterpret_cast<HWND>(fullscreenWindow->winId())) != FALSE;
    });
    checkMaximizedMargins(fullscreenWindow, QMargins());

    // 全屏状态一旦意外丢失，后续断言会连锁失败；这里在关键节点输出现场
    //（窗口/QWindow 几何、DPI、最大化与原生 zoom 状态），只在失败时打印。
    const auto reportFullscreenLoss = [fullscreenWindow](const char *stage) {
        if (fullscreenWindow->isFullScreen())
            return;
        HWND h = reinterpret_cast<HWND>(fullscreenWindow->winId());
        RECT wr = {0, 0, 0, 0};
        GetWindowRect(h, &wr);
        QWindow *win = fullscreenWindow->windowHandle();
        const QRect screenGeometry =
                (win ? win->screen() : QGuiApplication::primaryScreen())->geometry();
        const QRect windowGeometry = win ? win->geometry() : QRect();
        std::printf("LOST %s: maximized=%d zoomed=%d window=%ldx%ld logical=%dx%d"
                    " screen=%dx%d dpr=%.3f\n",
                    stage,
                    fullscreenWindow->isMaximized() ? 1 : 0,
                    IsZoomed(h) ? 1 : 0,
                    wr.right - wr.left, wr.bottom - wr.top,
                    windowGeometry.width(), windowGeometry.height(),
                    screenGeometry.width(), screenGeometry.height(),
                    fullscreenWindow->devicePixelRatioF());
    };

    fullscreenWindow->showFullScreen();
    reportFullscreenLoss("show call");
    check("fullscreen right after show",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    spinUntil([fullscreenWindow]() { return fullscreenWindow->isFullScreen(); });
    reportFullscreenLoss("entry events");
    check("fullscreen after entry events",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    spinUntil([fullscreenWindow]() {
        return fullscreenWindow->contentsMargins() == QMargins();
    });
    reportFullscreenLoss("entry settle");
    check("fullscreen after entry settle",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    check("fullscreen clears margins",
          fullscreenWindow->contentsMargins() == QMargins() ? 1 : 0, 1);

    // 全屏期间切换 Aero/可缩放：每一步都必须保持全屏，且不得重新叠加最大化补偿。
    // Qt 5 用临时样式模拟全屏，本库在全屏期间跳过原生样式变更、退出全屏后补应用；
    // 任何一步被踢出全屏都会连锁导致边缘命中与边距断言失败，故逐步断言并附状态。
    fullscreenHelper->setResizable(false);
    reportFullscreenLoss("resize off");
    check("fullscreen after resize off",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    fullscreenHelper->setAeroEnabled(false);
    reportFullscreenLoss("aero off");
    check("fullscreen after aero off",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    check("fullscreen margins stay clear",
          fullscreenWindow->contentsMargins() == QMargins() ? 1 : 0, 1);

    fullscreenHelper->setAeroEnabled(true);
    reportFullscreenLoss("aero on");
    check("fullscreen after aero on",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    fullscreenHelper->setResizable(true);
    reportFullscreenLoss("resize on");
    check("fullscreen after resize on",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    // 负向断言：给迟到的状态同步一个处理窗口，确认没有异步踢出全屏。
    processEventsFor(50);
    reportFullscreenLoss("after settle");
    check("fullscreen survives settle",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);
    check("fullscreen margins stay clear after restore",
          fullscreenWindow->contentsMargins() == QMargins() ? 1 : 0, 1);

    // 全屏状态下即使可缩放已开启，客户区边缘也不能返回缩放命中。
    RECT fullscreenClient = {0, 0, 0, 0};
    GetClientRect(reinterpret_cast<HWND>(fullscreenWindow->winId()), &fullscreenClient);
    check("fullscreen edge not resizable",
          isResizeHit(hitTestPhysical(
                          fullscreenWindow,
                          QPoint(fullscreenClient.right - 1,
                                 (fullscreenClient.bottom - 1) / 2))) ? 1 : 0, 0);

    fullscreenWindow->showNormal();
    spinUntil([fullscreenWindow]() {
        return !fullscreenWindow->isFullScreen() && !fullscreenWindow->isMaximized();
    });
    check("margins stay clear after fullscreen",
          fullscreenWindow->contentsMargins() == QMargins() ? 1 : 0, 1);

    // 退出全屏后必须仍能最大化并重新叠加补偿。
    SendMessage(reinterpret_cast<HWND>(fullscreenWindow->winId()),
                WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    spinUntil([fullscreenWindow]() {
        return IsZoomed(reinterpret_cast<HWND>(fullscreenWindow->winId())) != FALSE;
    });
    checkMaximizedMargins(fullscreenWindow, QMargins());

    SendMessage(reinterpret_cast<HWND>(fullscreenWindow->winId()),
                WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([fullscreenWindow]() {
        return IsZoomed(reinterpret_cast<HWND>(fullscreenWindow->winId())) == FALSE;
    });

    // 回归：全屏内关闭 Aero/可缩放，保持关闭状态直接退出全屏。
    // Qt 会恢复进入全屏前保存的样式位，库必须在退出时补应用关闭状态，
    // 否则窗口会带着可缩放/最大化能力返回普通状态。
    fullscreenWindow->showFullScreen();
    spinUntil([fullscreenWindow]() { return fullscreenWindow->isFullScreen(); });
    fullscreenHelper->setResizable(false);
    fullscreenHelper->setAeroEnabled(false);
    processEventsFor(50);
    check("second fullscreen survives toggles",
          fullscreenWindow->isFullScreen() ? 1 : 0, 1);

    fullscreenWindow->showNormal();
    spinUntil([fullscreenWindow]() {
        return !fullscreenWindow->isFullScreen() && !fullscreenWindow->isMaximized();
    });
    const HWND exitedHwnd = reinterpret_cast<HWND>(fullscreenWindow->winId());
    const LONG_PTR disabledStyle = GetWindowLongPtr(exitedHwnd, GWL_STYLE);
    check("disabled exit drops thick frame",
          (disabledStyle & WS_THICKFRAME) ? 1 : 0, 0);
    check("disabled exit drops max box",
          (disabledStyle & WS_MAXIMIZEBOX) ? 1 : 0, 0);
    check("disabled exit drops caption",
          (disabledStyle & WS_CAPTION) ? 1 : 0, 0);
    check("disabled exit margins clear",
          fullscreenWindow->contentsMargins() == QMargins() ? 1 : 0, 1);

    // 最大化能力：直接 SC_MAXIMIZE 即便缺少 WS_MAXIMIZEBOX 也可能生效（实测
    // 会最大化），不能作为探针；用户侧入口受样式位门控，库侧入口则由
    // toggleMaximized() 的 canMaximize() 判断拦截，这里验证后者无效。
    fullscreenHelper->toggleMaximized();
    processEventsFor(100);
    check("disabled exit cannot maximize", IsZoomed(exitedHwnd) ? 1 : 0, 0);

    // 关闭状态不得粘滞：重新开启后样式位与最大化能力恢复。
    fullscreenHelper->setAeroEnabled(true);
    fullscreenHelper->setResizable(true);
    const LONG_PTR reenabledStyle = GetWindowLongPtr(exitedHwnd, GWL_STYLE);
    check("re-enable restores thick frame",
          (reenabledStyle & WS_THICKFRAME) ? 1 : 0, 1);
    check("re-enable restores max box",
          (reenabledStyle & WS_MAXIMIZEBOX) ? 1 : 0, 1);
    fullscreenHelper->toggleMaximized();
    const bool reenabledZoomed =
            spinUntil([exitedHwnd]() { return IsZoomed(exitedHwnd) != FALSE; });
    check("re-enable can maximize", reenabledZoomed ? 1 : 0, 1);
    SendMessage(exitedHwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([exitedHwnd]() { return IsZoomed(exitedHwnd) == FALSE; });
    delete fullscreenWindow;
    app.processEvents();
}

void runDestructorScenario()
{
    // helper 析构期间不得再通知外部：宿主通常先 delete ui、再销毁成员 helper，
    // 悬停信号若在此时发出，外部槽会访问已释放控件。制造悬停态后显式销毁
    // helper，悬停信号计数必须保持不变。
    QWidget *tearWindow = new QWidget;
    tearWindow->setWindowFlags(tearWindow->windowFlags() | Qt::Window
                               | Qt::FramelessWindowHint);
    tearWindow->resize(300, 200);
    auto *tearBar = new QWidget(tearWindow);
    tearBar->setFixedHeight(32);
    auto *tearMax = new QPushButton(tearBar);
    tearMax->setFixedSize(28, 28);
    auto *tearBarLayout = new QHBoxLayout(tearBar);
    tearBarLayout->setContentsMargins(0, 0, 0, 0);
    tearBarLayout->addStretch();
    tearBarLayout->addWidget(tearMax);
    auto *tearLayout = new QVBoxLayout(tearWindow);
    tearLayout->setContentsMargins(0, 0, 0, 0);
    tearLayout->addWidget(tearBar);
    tearLayout->addStretch();

    auto *tearHelper = new winframeless::FramelessWindow(tearWindow);
    tearHelper->attach(tearBar, tearMax);

    int tearHoverEvents = 0;
    QObject::connect(tearHelper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                     tearWindow, [&tearHoverEvents](bool) { ++tearHoverEvents; });

    tearWindow->show();
    spinUntil([tearWindow]() { return tearWindow->internalWinId() != 0; });
    const QPoint tearMaxPos = tearMax->mapTo(tearWindow, tearMax->rect().center());
    SendMessage(reinterpret_cast<HWND>(tearWindow->winId()), WM_NCMOUSEMOVE,
                HTMAXBUTTON, screenLParam(tearWindow, tearMaxPos));
    check("destroy test hover", tearHoverEvents, 1);

    delete tearHelper;
    check("no hover signal on destroy", tearHoverEvents, 1);
    delete tearWindow;
}

void runMinimizedRestoreScenario()
{
    // 最大化 → 最小化 → 关闭可缩放：最小化时系统会清掉 WS_MAXIMIZE，
    // "还原成最大化"的记忆存在窗口放置信息里。库不得把窗口从任务栏弹出；
    // 用户还原时系统会恢复成最大化，库必须立即撤销，不能带着已移除的
    // WS_MAXIMIZEBOX 停在最大化状态。
    QWidget window;
    window.setWindowFlags(window.windowFlags() | Qt::Window | Qt::FramelessWindowHint);
    auto *helper = winframeless::FramelessWindow::install(&window);
    window.resize(300, 200);
    window.show();
    spinUntil([&window]() { return window.internalWinId() != 0; });
    const HWND hwnd = reinterpret_cast<HWND>(window.winId());

    SendMessage(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    spinUntil([hwnd]() { return IsZoomed(hwnd) != FALSE; });

    window.showMinimized();
    spinUntil([&window]() { return window.isMinimized(); });

    helper->setResizable(false);
    // 负向断言：给可能被错误投递的还原消息一个处理窗口。
    processEventsFor(50);
    check("resize off keeps minimized", window.isMinimized() ? 1 : 0, 1);

    // 模拟任务栏还原：系统按最小化前的记忆恢复到最大化，库异步撤销。
    ShowWindow(hwnd, SW_RESTORE);
    const bool bouncedNormal = spinUntil([hwnd]() { return IsZoomed(hwnd) == FALSE; });
    check("restore after disabled resize exits zoom", bouncedNormal ? 1 : 0, 1);
    const bool unminimized = spinUntil([&window]() { return !window.isMinimized(); });
    check("restore after disabled resize unminimizes", unminimized ? 1 : 0, 1);
    check("disabled window drops max style",
          (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_MAXIMIZEBOX) ? 1 : 0, 0);
    check("minimized restore margins clear",
          window.contentsMargins() == QMargins() ? 1 : 0, 1);
}

void runInstallContractScenario()
{
    // 已显示窗口：install() 必须 fail-closed，不改标志、不返回实例。
    QWidget visibleWindow;
    visibleWindow.setWindowFlags(visibleWindow.windowFlags() | Qt::Window);
    visibleWindow.show();
    spinUntil([&visibleWindow]() { return visibleWindow.internalWinId() != 0; });
    check("install rejects visible window",
          winframeless::FramelessWindow::install(&visibleWindow) == nullptr ? 1 : 0, 1);
    check("install keeps visible flags",
          (visibleWindow.windowFlags() & Qt::FramelessWindowHint) ? 0 : 1, 1);

    // 可见窗口已有成员写法实例但缺少无边框标志：不能安全补标志，必须 fail-closed。
    QWidget visibleMemberWindow;
    winframeless::FramelessWindow visibleMemberHelper(&visibleMemberWindow);
    visibleMemberWindow.show();
    spinUntil([&visibleMemberWindow]() { return visibleMemberWindow.internalWinId() != 0; });
    check("install rejects flagless visible helper",
          winframeless::FramelessWindow::install(&visibleMemberWindow) == nullptr ? 1 : 0, 1);
    check("flagless visible helper untouched",
          (visibleMemberWindow.windowFlags() & Qt::FramelessWindowHint) ? 0 : 1, 1);

    // 成员写法的实例也挂在 owner 名下：install() 应复用，而不是再建一个。
    QWidget memberWindow;
    winframeless::FramelessWindow memberHelper(&memberWindow);
    check("install reuses member helper",
          winframeless::FramelessWindow::install(&memberWindow) == &memberHelper ? 1 : 0, 1);
    check("install completes member flags",
          (memberWindow.windowFlags() & Qt::FramelessWindowHint) ? 1 : 0, 1);
}

void runTitleBarScenario()
{
    // TitleBar：attach 自动接管最大化按钮与悬停，点击走 maximizeRequested。
    QWidget barWindow;
    barWindow.setWindowTitle(QStringLiteral("titlebar"));
    auto *barHelper = winframeless::FramelessWindow::install(&barWindow);
    auto *bar = new winframeless::TitleBar(&barWindow);
    bar->setTitle(QStringLiteral("Hello"));
    auto *titleLayout = new QVBoxLayout(&barWindow);
    titleLayout->setContentsMargins(0, 0, 0, 0);
    titleLayout->addWidget(bar);
    titleLayout->addStretch();
    barHelper->attach(bar);

    check("titlebar keeps title", bar->title() == QStringLiteral("Hello") ? 1 : 0, 1);
    check("titlebar wires maximize button",
          barHelper->maximizeButton() == bar->maximizeButton() ? 1 : 0, 1);
    check("titlebar has close button", bar->closeButton() != nullptr ? 1 : 0, 1);

    barWindow.resize(420, 240);
    barWindow.show();
    spinUntil([&barWindow]() { return barWindow.internalWinId() != 0; });

    // 字体变化后标题必须按新字体重新省略：宽度不变也不能保留旧字形的截断位置。
    bar->setTitle(QString(200, QLatin1Char('W')));
    QCoreApplication::processEvents();
    QLabel *titleLabel = nullptr;
    for (QLabel *label : bar->findChildren<QLabel *>()) {
        if (!label->text().isEmpty())
            titleLabel = label;
    }
    check("titlebar elides long title",
          (titleLabel && titleLabel->text().endsWith(QChar(0x2026))) ? 1 : 0, 1);
    const QString elidedBefore = titleLabel ? titleLabel->text() : QString();
    const int titleWidthBefore = titleLabel ? titleLabel->width() : 0;
    if (titleLabel) {
        QFont larger = titleLabel->font();
        larger.setPointSizeF(larger.pointSizeF() * 1.5);
        titleLabel->setFont(larger);
    }
    QCoreApplication::processEvents();
    check("titlebar font change keeps width",
          (titleLabel && titleLabel->width() == titleWidthBefore) ? 1 : 0, 1);
    check("titlebar re-elides on font change",
          (titleLabel && titleLabel->text() != elidedBefore) ? 1 : 0, 1);
    bar->setTitle(QStringLiteral("Hello"));

    // 自动图标：宿主 windowIcon 变化应同步到 TitleBar。
    QPixmap hostIcon(16, 16);
    hostIcon.fill(Qt::red);
    barWindow.setWindowIcon(QIcon(hostIcon));
    spinUntil([&bar]() {
        return bar->icon().pixmap(16, 16).toImage().pixelColor(8, 8) == QColor(Qt::red);
    });
    check("titlebar follows host icon",
          bar->icon().pixmap(16, 16).toImage().pixelColor(8, 8) == QColor(Qt::red) ? 1 : 0, 1);

    // 显式图标优先：宿主后续换图标不得覆盖。
    QPixmap explicitIcon(16, 16);
    explicitIcon.fill(Qt::blue);
    bar->setIcon(QIcon(explicitIcon));
    QPixmap otherHostIcon(16, 16);
    otherHostIcon.fill(Qt::green);
    barWindow.setWindowIcon(QIcon(otherHostIcon));
    // 负向断言：给可能被错误同步的图标一个处理窗口。
    processEventsFor(50);
    check("explicit icon kept",
          bar->icon().pixmap(16, 16).toImage().pixelColor(8, 8) == QColor(Qt::blue) ? 1 : 0, 1);

    // 空图标恢复自动跟随。
    bar->setIcon(QIcon());
    spinUntil([&bar]() {
        return bar->icon().pixmap(16, 16).toImage().pixelColor(8, 8) == QColor(Qt::green);
    });
    check("empty icon restores auto",
          bar->icon().pixmap(16, 16).toImage().pixelColor(8, 8) == QColor(Qt::green) ? 1 : 0, 1);

    const HWND barHwnd = reinterpret_cast<HWND>(barWindow.winId());
    QWidget *barMax = bar->maximizeButton();
    const QPoint barMaxPos = barMax->mapTo(&barWindow, barMax->rect().center());
    SendMessage(barHwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&barWindow, barMaxPos));
    check("titlebar hover wired", bar->isMaximizeButtonHovered() ? 1 : 0, 1);

    static_cast<QAbstractButton *>(barMax)->click();
    spinUntil([&barHwnd]() { return IsZoomed(barHwnd) != FALSE; });
    check("titlebar maximize by button", IsZoomed(barHwnd) ? 1 : 0, 1);

    SendMessage(barHwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([&barHwnd]() { return IsZoomed(barHwnd) == FALSE; });

    // 窗口不可最大化时，标题栏的最大化键应同步置灰，而不是留下一个死键。
    barHelper->setResizable(false);
    check("titlebar max disabled", bar->isMaximizeEnabled() ? 0 : 1, 1);
    barHelper->setResizable(true);
    check("titlebar max re-enabled", bar->isMaximizeEnabled() ? 1 : 0, 1);

    bar->setMaximizeButtonVisible(false);
    check("titlebar max hidden", bar->maximizeButton()->isVisible() ? 0 : 1, 1);
    bar->setMaximizeButtonVisible(true);
    check("titlebar max shown", bar->maximizeButton()->isVisible() ? 1 : 0, 1);

    // 更换标题栏：先复位旧 TitleBar 的悬停高亮，再把接线迁移到新标题栏。
    // 最大化/还原会让窗口尺寸变化并触发标题栏重排，缓存的坐标在高缩放下
    // 偶发偏移一像素；发送前强制布局并按当前几何现算。
    barWindow.layout()->activate();
    const QPoint swapPos = barMax->mapTo(&barWindow, barMax->rect().center());
    SendMessage(barHwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&barWindow, swapPos));
    check("titlebar hover before swap", bar->isMaximizeButtonHovered() ? 1 : 0, 1);

    // 接入方也可能使用同一对对象作为信号源和上下文，换栏不能误断这些连接。
    int externalRequests = 0;
    bool externalHover = false;
    QObject::connect(bar, &winframeless::TitleBar::maximizeRequested, barHelper,
                     [&externalRequests]() { ++externalRequests; });
    QObject::connect(barHelper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                     bar, [&externalHover](bool hovered) { externalHover = hovered; });

    auto *secondBar = new winframeless::TitleBar(&barWindow);
    secondBar->setTitle(QStringLiteral("Second"));
    titleLayout->addWidget(secondBar);
    secondBar->show();
    barHelper->attach(secondBar);
    check("old titlebar hover reset", bar->isMaximizeButtonHovered() ? 0 : 1, 1);

    // 旧标题栏的点击不再触发最大化（接线已断开）。
    static_cast<QAbstractButton *>(barMax)->click();
    check("external request connection kept", externalRequests, 1);
    processEventsFor(100);
    check("old titlebar click inert", IsZoomed(barHwnd) ? 0 : 1, 1);

    // 新标题栏接管悬停反馈与最大化。
    barWindow.layout()->activate();
    QWidget *secondMax = secondBar->maximizeButton();
    const QPoint secondMaxPos =
            secondMax->mapTo(&barWindow, secondMax->rect().center());
    SendMessage(barHwnd, WM_NCMOUSEMOVE, HTMAXBUTTON,
                screenLParam(&barWindow, secondMaxPos));
    check("new titlebar hover wired", secondBar->isMaximizeButtonHovered() ? 1 : 0, 1);
    check("external hover connection kept", externalHover ? 1 : 0, 1);
    SendMessage(barHwnd, WM_NCMOUSELEAVE, 0, 0);

    static_cast<QAbstractButton *>(secondMax)->click();
    spinUntil([&barHwnd]() { return IsZoomed(barHwnd) != FALSE; });
    check("new titlebar maximizes", IsZoomed(barHwnd) ? 1 : 0, 1);
    SendMessage(barHwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    spinUntil([&barHwnd]() { return IsZoomed(barHwnd) == FALSE; });

    // 手动销毁 helper 时，已接线且存活的 TitleBar 必须同步复位悬停高亮：
    // 析构先断开信号，若不复位镜像状态，该区域由系统接管，高亮不会自愈。
    barWindow.layout()->activate();
    SendMessage(barHwnd, WM_NCMOUSEMOVE, HTMAXBUTTON,
                screenLParam(&barWindow,
                             secondMax->mapTo(&barWindow, secondMax->rect().center())));
    check("hover before helper destroy", secondBar->isMaximizeButtonHovered() ? 1 : 0, 1);
    delete barHelper;
    check("hover reset on helper destroy",
          secondBar->isMaximizeButtonHovered() ? 0 : 1, 1);

    // 普通标题栏：attach(titleBar) 不得清空用户手动设置的按钮（旧行为会清空）。
    QWidget plainWindow;
    auto *plainHelper = winframeless::FramelessWindow::install(&plainWindow);
    auto *plainBar = new QWidget(&plainWindow);
    auto *builtInBar = new winframeless::TitleBar(&plainWindow);
    plainHelper->attach(builtInBar);
    plainHelper->attach(plainBar);
    check("plain bar drops automatic button",
          plainHelper->maximizeButton() == nullptr ? 1 : 0, 1);
    plainHelper->attach(builtInBar);
    auto *manualMax = new QPushButton(&plainWindow);
    plainHelper->setMaximizeButton(manualMax);
    plainHelper->attach(plainBar);
    check("attach keeps manual max button",
          plainHelper->maximizeButton() == manualMax ? 1 : 0, 1);
    plainHelper->attach(plainBar, nullptr);
    check("attach nullptr clears max button",
          plainHelper->maximizeButton() == nullptr ? 1 : 0, 1);
}

// 悬停信号的槽函数允许同步销毁 helper（见遮罩场景约定）。公开 setter / attach
// 在 cancelMaximizeButtonPress() 发出 hover=false 后必须立即停止操作 this：
// 既不能写已释放的成员，也不能在析构摘除后重新挂回窗口子类钩子与属性。
void runHoverDeleteReentrancyScenario(int onlyMode = -1)
{
    const char *caseNames[8] = {
        "setResizable",
        "setAeroEnabled",
        "setMaximizeButton",
        "setTitleBar auto",
        "attach1 to builtIn",
        "attach1 to plain",
        "attach2 plain bar",
        "attach2 auto old bar"
    };

    for (int mode = 0; mode < 8; ++mode) {
        if (onlyMode >= 0 && mode != onlyMode)
            continue;
        QWidget *window = new QWidget;
        window->setWindowFlags(window->windowFlags() | Qt::Window
                               | Qt::FramelessWindowHint);
        window->resize(360, 220);

        auto *layout = new QVBoxLayout(window);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        // mode 3/5/7 的旧栏带自动最大化按钮，让 setTitleBar 内部走解绑分支；
        // 其余为手动按钮，覆盖 attach 自身后续调 bindMaximizeButton/setMaximizeButton 的路径。
        const bool oldBuiltIn = (mode == 3 || mode == 5 || mode == 7);
        QWidget *oldBar = nullptr;
        QWidget *hoverButton = nullptr;
        winframeless::TitleBar *oldBuiltInBar = nullptr;
        if (oldBuiltIn) {
            oldBuiltInBar = new winframeless::TitleBar(window);
            oldBar = oldBuiltInBar;
            hoverButton = oldBuiltInBar->maximizeButton();
        } else {
            auto *plainBar = new QWidget(window);
            plainBar->setFixedHeight(32);
            auto *btn = new QPushButton(plainBar);
            btn->setFixedSize(28, 28);
            auto *bl = new QHBoxLayout(plainBar);
            bl->setContentsMargins(0, 0, 0, 0);
            bl->addStretch();
            bl->addWidget(btn);
            oldBar = plainBar;
            hoverButton = btn;
        }
        layout->addWidget(oldBar);
        layout->addStretch();

        auto *helper = new winframeless::FramelessWindow(window);
        if (oldBuiltIn)
            helper->attach(oldBuiltInBar);
        else
            helper->attach(oldBar, hoverButton);

        window->show();
        spinUntil([window]() { return window->internalWinId() != 0; });
        layout->activate();
        QCoreApplication::processEvents();

        const HWND hwnd = reinterpret_cast<HWND>(window->winId());
        QPointer<winframeless::FramelessWindow> guard(helper);
        bool hovered = false;
        int hoverSignals = 0;
        QObject::connect(helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                         window, [&hovered, &hoverSignals](bool inside) {
            hovered = inside;
            ++hoverSignals;
        });

        const QPoint pos = hoverButton->mapTo(window, hoverButton->rect().center());
        SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(window, pos));

        char label[128];
        std::snprintf(label, sizeof(label), "hover-del %.20s hover ready", caseNames[mode]);
        check(label, (guard && hovered && hoverSignals == 1) ? 1 : 0, 1);

        int deletes = 0;
        QObject::connect(helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                         window, [helper, &deletes](bool inside) {
            if (!inside) {
                ++deletes;
                delete helper;
            }
        });

        switch (mode) {
        case 0:
            helper->setResizable(false);
            break;
        case 1:
            helper->setAeroEnabled(false);
            break;
        case 2: {
            auto *otherBtn = new QPushButton(oldBar);
            helper->setMaximizeButton(otherBtn);
            break;
        }
        case 3: {
            auto *plainOther = new QWidget(window);
            helper->setTitleBar(plainOther);
            break;
        }
        case 4: {
            auto *newBuiltIn = new winframeless::TitleBar(window);
            layout->addWidget(newBuiltIn);
            helper->attach(newBuiltIn);
            break;
        }
        case 5: {
            auto *plainOther = new QWidget(window);
            layout->addWidget(plainOther);
            helper->attach(plainOther);
            break;
        }
        case 6:
        case 7: {
            auto *plainOther = new QWidget(window);
            auto *otherMax = new QPushButton(plainOther);
            layout->addWidget(plainOther);
            helper->attach(plainOther, otherMax);
            break;
        }
        }

        std::snprintf(label, sizeof(label), "hover-del %.20s helper gone once", caseNames[mode]);
        check(label, (guard.isNull() && deletes == 1) ? 1 : 0, 1);
        std::snprintf(label, sizeof(label), "hover-del %.20s hook not revived", caseNames[mode]);
        check(label, GetPropW(hwnd, L"WinFrameless.Instance") == nullptr ? 1 : 0, 1);

        delete window;
        QCoreApplication::processEvents();
    }

    // 正向对照：槽只更新状态、不销毁 helper 时，守卫不得吞掉后续正常的样式与绑定更新。
    if (onlyMode >= 0 && onlyMode != 8)
        return;

    QWidget window;
    window.setWindowFlags(window.windowFlags() | Qt::Window | Qt::FramelessWindowHint);
    window.resize(360, 200);
    auto *bar = new QWidget(&window);
    bar->setFixedHeight(32);
    auto *maxBtn = new QPushButton(bar);
    maxBtn->setFixedSize(28, 28);
    auto *otherBtn = new QPushButton(bar);
    otherBtn->setFixedSize(28, 28);
    auto *barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(0, 0, 0, 0);
    barLayout->addStretch();
    barLayout->addWidget(maxBtn);
    barLayout->addWidget(otherBtn);
    auto *layout = new QVBoxLayout(&window);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(bar);
    layout->addStretch();

    winframeless::FramelessWindow helper(&window);
    helper.attach(bar, maxBtn);
    bool liveHovered = false;
    int liveHoverEvents = 0;
    QObject::connect(&helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                     &window, [&liveHovered, &liveHoverEvents](bool inside) {
        liveHovered = inside;
        ++liveHoverEvents;
    });

    window.show();
    spinUntil([&window]() { return window.internalWinId() != 0; });
    layout->activate();
    QCoreApplication::processEvents();

    const HWND hwnd = reinterpret_cast<HWND>(window.winId());
    const QPoint maxPos = maxBtn->mapTo(&window, maxBtn->rect().center());
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, maxPos));
    check("hover-live initial hover", liveHovered ? 1 : 0, 1);

    helper.setResizable(false);
    check("hover-live setResizable keeps helper hover reset",
          (liveHovered ? 0 : 1), 1);
    check("hover-live hook belongs to live helper",
          GetPropW(hwnd, L"WinFrameless.Instance") == static_cast<void *>(&helper) ? 1 : 0, 1);
    spinUntil([hwnd]() { return (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_THICKFRAME) == 0; });
    check("hover-live thick frame removed",
          (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_THICKFRAME) ? 1 : 0, 0);

    helper.setResizable(true);
    layout->activate();
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON,
                screenLParam(&window, maxBtn->mapTo(&window, maxBtn->rect().center())));
    check("hover-live re-hover before rebind", liveHovered ? 1 : 0, 1);

    helper.setMaximizeButton(otherBtn);
    check("hover-live rebind unhovers old button", liveHovered ? 0 : 1, 1);
    check("hover-live rebind sets new button", helper.maximizeButton() == otherBtn ? 1 : 0, 1);
    layout->activate();
    const QPoint otherPos = otherBtn->mapTo(&window, otherBtn->rect().center());
    check("hover-live new button returns HTMAXBUTTON", hitTest(&window, otherPos), HTMAXBUTTON);
    check("hover-live old button drops HTMAXBUTTON",
          hitTest(&window, maxBtn->mapTo(&window, maxBtn->rect().center())), HTCLIENT);
}

// 在原生消息（如 SC_RESTORE 触发的 WM_SYSCOMMAND）同步派发期间销毁 helper 的宿主窗口，
// 模拟接入方在自定义 nativeEvent / 窗口过程回调里卸载无边框模块。
class NativeEventDeleteWindow : public QWidget
{
public:
    NativeEventDeleteWindow() : m_target(nullptr), m_armed(false) {}

    winframeless::FramelessWindow *m_target;
    bool m_armed;

protected:
    bool nativeEvent(const QByteArray &eventType, void *message,
                     winframeless::FramelessWindow::NativeEventResult *result) override
    {
        MSG *msg = static_cast<MSG *>(message);
        if (m_armed && m_target && msg && msg->message == WM_SYSCOMMAND
                && (msg->wParam & 0xFFF0) == SC_RESTORE) {
            m_armed = false;
            delete m_target;
            m_target = nullptr;
        }
        return QWidget::nativeEvent(eventType, message, result);
    }
};

// 悬停信号的槽（以及 restoreIfCannotMaximize 同步消息里的 nativeEvent）销毁 helper 时，
// 窗口 Hide / 状态变化与 setResizable / setAeroEnabled 都不得继续读写 this。
void runHoverDeleteEventScenario(int onlyCase = -1)
{
    // 0: window->hide()（QEvent::Hide）；1: 公开 handleWindowStateChange()；
    // 2: window->showFullScreen()（事件过滤器走 WindowStateChange）
    const char *eventCaseNames[3] = { "window-hide", "state-method", "window-fullscreen" };
    for (int mode = 0; mode < 3; ++mode) {
        if (onlyCase >= 0 && mode != onlyCase)
            continue;
        QWidget *window = new QWidget;
        window->setWindowFlags(window->windowFlags() | Qt::Window
                               | Qt::FramelessWindowHint);
        window->resize(360, 220);

        auto *bar = new QWidget(window);
        bar->setFixedHeight(32);
        auto *btn = new QPushButton(bar);
        btn->setFixedSize(28, 28);
        auto *bl = new QHBoxLayout(bar);
        bl->setContentsMargins(0, 0, 0, 0);
        bl->addStretch();
        bl->addWidget(btn);
        auto *layout = new QVBoxLayout(window);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(bar);
        layout->addStretch();

        auto *helper = new winframeless::FramelessWindow(window);
        helper->attach(bar, btn);

        bool hovered = false;
        QObject::connect(helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                         window, [&hovered](bool inside) { hovered = inside; });

        window->show();
        spinUntil([window]() { return window->internalWinId() != 0; });
        layout->activate();
        QCoreApplication::processEvents();

        const HWND hwnd = reinterpret_cast<HWND>(window->winId());
        const QPoint pos = btn->mapTo(window, btn->rect().center());
        SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(window, pos));

        char label[128];
        std::snprintf(label, sizeof(label), "hover-del %.20s hover ready", eventCaseNames[mode]);
        check(label, hovered ? 1 : 0, 1);
        if (!hovered) {
            delete window;
            continue;
        }

        QPointer<winframeless::FramelessWindow> guard(helper);
        int deletes = 0;
        QObject::connect(helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                         window, [helper, &deletes](bool inside) {
            if (!inside) {
                ++deletes;
                delete helper;
            }
        });

        if (mode == 0)
            window->hide();
        else if (mode == 1)
            helper->handleWindowStateChange();
        else
            window->showFullScreen();

        std::snprintf(label, sizeof(label), "hover-del %.20s helper gone once", eventCaseNames[mode]);
        check(label, (guard.isNull() && deletes == 1) ? 1 : 0, 1);
        std::snprintf(label, sizeof(label), "hover-del %.20s hook removed", eventCaseNames[mode]);
        check(label, GetPropW(hwnd, L"WinFrameless.Instance") == nullptr ? 1 : 0, 1);

        window->hide();
        delete window;
        QCoreApplication::processEvents();
    }

    // 3/4: 最大化状态下 setResizable(false) / setAeroEnabled(false) 在
    // restoreIfCannotMaximize() 的同步 SC_RESTORE 里被 nativeEvent 销毁 helper。
    const char *restoreCaseNames[2] = { "setResizable", "setAeroEnabled" };
    for (int mode = 0; mode < 2; ++mode) {
        const int caseIndex = mode + 3;
        if (onlyCase >= 0 && caseIndex != onlyCase)
            continue;

        auto *window = new NativeEventDeleteWindow;
        window->setWindowFlags(window->windowFlags() | Qt::Window
                               | Qt::FramelessWindowHint);
        window->resize(360, 220);
        auto *bar = new QWidget(window);
        bar->setFixedHeight(32);
        auto *btn = new QPushButton(bar);
        btn->setFixedSize(28, 28);
        auto *bl = new QHBoxLayout(bar);
        bl->setContentsMargins(0, 0, 0, 0);
        bl->addStretch();
        bl->addWidget(btn);
        auto *layout = new QVBoxLayout(window);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(bar);
        layout->addStretch();

        auto *helper = new winframeless::FramelessWindow(window);
        helper->attach(bar, btn);
        window->show();
        spinUntil([window]() { return window->internalWinId() != 0; });
        const HWND hwnd = reinterpret_cast<HWND>(window->winId());
        SendMessage(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
        spinUntil([hwnd]() { return IsZoomed(hwnd) != FALSE; });

        char label[128];
        std::snprintf(label, sizeof(label), "hover-del restore %s zoomed", restoreCaseNames[mode]);
        check(label, IsZoomed(hwnd) ? 1 : 0, 1);

        QPointer<winframeless::FramelessWindow> guard(helper);
        window->m_target = helper;
        window->m_armed = true;
        if (mode == 0)
            helper->setResizable(false);
        else
            helper->setAeroEnabled(false);

        std::snprintf(label, sizeof(label), "hover-del restore %s helper gone",
                      restoreCaseNames[mode]);
        check(label, (guard.isNull() && window->m_target == nullptr
                      && !window->m_armed) ? 1 : 0, 1);
        std::snprintf(label, sizeof(label), "hover-del restore %s hook removed",
                      restoreCaseNames[mode]);
        check(label, GetPropW(hwnd, L"WinFrameless.Instance") == nullptr ? 1 : 0, 1);

        delete window;
        QCoreApplication::processEvents();
    }
}

// 在指定事件到达时销毁独立的观察者 helper：事件接收者本身保持存活，
// 不触发 Qt 在接收者自身过滤器里自删对象的问题。
class DeleteHelperOnEventFilter : public QObject
{
public:
    DeleteHelperOnEventFilter(QEvent::Type type, winframeless::FramelessWindow *target)
        : m_type(type), m_target(target), m_deletes(0) {}

    int m_deletes;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == m_type && m_target) {
            winframeless::FramelessWindow *target = m_target;
            m_target = nullptr;
            ++m_deletes;
            delete target;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QEvent::Type m_type;
    winframeless::FramelessWindow *m_target;
};

// 在 SetWindowPos(SWP_FRAMECHANGED) 同步派发的 WM_WINDOWPOSCHANGING 里销毁 helper。
class WindowPosDeleteWindow : public QWidget
{
public:
    WindowPosDeleteWindow() : m_target(nullptr), m_armed(false) {}

    winframeless::FramelessWindow *m_target;
    bool m_armed;

protected:
    bool nativeEvent(const QByteArray &eventType, void *message,
                     winframeless::FramelessWindow::NativeEventResult *result) override
    {
        MSG *msg = static_cast<MSG *>(message);
        if (m_armed && m_target && msg && msg->message == WM_WINDOWPOSCHANGING) {
            m_armed = false;
            delete m_target;
            m_target = nullptr;
        }
        return QWidget::nativeEvent(eventType, message, result);
    }
};

// applyNativeStyle 的 SetWindowPos 与 setResizable/setAeroEnabled 尾部的
// setWindowFlags / setEnabled 都会同步派发外部事件；期间销毁 helper 后不得再
// 读写已释放对象，也不得在析构摘除后重新挂回原生窗口钩子。
void runNativeStyleAndSetterDeleteScenario()
{
    // 1: apply() -> applyNativeStyle() -> SetWindowPos -> nativeEvent(WM_WINDOWPOSCHANGING)
    {
        WindowPosDeleteWindow *window = new WindowPosDeleteWindow;
        window->setWindowFlags(window->windowFlags() | Qt::Window | Qt::FramelessWindowHint);
        window->resize(360, 220);
        window->show();
        spinUntil([window]() { return window->internalWinId() != 0; });
        auto *helper = new winframeless::FramelessWindow(window);
        window->m_target = helper;
        const HWND hwnd = reinterpret_cast<HWND>(window->internalWinId());
        // 人为去掉 WS_THICKFRAME，保证 apply() 进入 SetWindowPos(SWP_FRAMECHANGED)。
        SetWindowLongPtr(hwnd, GWL_STYLE,
                         GetWindowLongPtr(hwnd, GWL_STYLE) & ~static_cast<LONG_PTR>(WS_THICKFRAME));
        QPointer<winframeless::FramelessWindow> guard(helper);
        window->m_armed = true;
        helper->apply();
        check("hover-del apply nativeEvent helper gone once",
              (guard.isNull() && window->m_target == nullptr && !window->m_armed) ? 1 : 0, 1);
        check("hover-del apply nativeEvent hook removed",
              GetPropW(reinterpret_cast<HWND>(window->internalWinId()),
                       L"WinFrameless.Instance") == nullptr ? 1 : 0, 1);
        delete window;
        QCoreApplication::processEvents();
    }

    // 2: 隐藏但已有原生句柄的窗口，setResizable(false) 改标志触发 WinIdChange 删除 helper
    {
        QWidget *window = new QWidget;
        window->setWindowFlags(window->windowFlags() | Qt::Window | Qt::FramelessWindowHint);
        window->resize(360, 220);
        window->winId();
        auto *helper = new winframeless::FramelessWindow(window);
        DeleteHelperOnEventFilter filter(QEvent::WinIdChange, helper);
        window->installEventFilter(&filter);
        QPointer<winframeless::FramelessWindow> guard(helper);
        helper->setResizable(false);
        check("hover-del setResizable WinIdChange helper gone once",
              (guard.isNull() && filter.m_deletes == 1) ? 1 : 0, 1);
        check("hover-del setResizable WinIdChange hook removed",
              GetPropW(reinterpret_cast<HWND>(window->internalWinId()),
                       L"WinFrameless.Instance") == nullptr ? 1 : 0, 1);
        delete window;
        QCoreApplication::processEvents();
    }

    // 3: setAeroEnabled(true) 时 canMaximize() 为 true（不进入禁用守卫块），
    //    setEnabled(true) 的 EnabledChange 事件过滤器删除 helper
    {
        QWidget *window = new QWidget;
        window->setWindowFlags(window->windowFlags() | Qt::Window | Qt::FramelessWindowHint);
        window->resize(360, 220);
        auto *bar = new winframeless::TitleBar(window);
        bar->setGeometry(0, 0, window->width(), bar->height());
        auto *helper = new winframeless::FramelessWindow(window);
        helper->attach(bar);
        helper->setAeroEnabled(false);
        window->show();
        spinUntil([window]() { return window->internalWinId() != 0; });
        QWidget *maxButton = bar->maximizeButton();
        DeleteHelperOnEventFilter filter(QEvent::EnabledChange, helper);
        maxButton->installEventFilter(&filter);
        QPointer<winframeless::FramelessWindow> guard(helper);
        helper->setAeroEnabled(true);
        check("hover-del setAeroEnabled EnabledChange helper gone once",
              (guard.isNull() && filter.m_deletes == 1) ? 1 : 0, 1);
        check("hover-del setAeroEnabled EnabledChange hook removed",
              GetPropW(reinterpret_cast<HWND>(window->internalWinId()),
                       L"WinFrameless.Instance") == nullptr ? 1 : 0, 1);
        delete window;
        QCoreApplication::processEvents();
    }
}

// 内置 TitleBar 改绑其他最大化按钮后，内置按钮不得再镜像当前按钮的悬停信号。
void runRebindTitleBarHoverScenario()
{
    // 必须在 window 之前声明：window 析构触发 Hide 复位悬停时仍可能回调下面的槽。
    int hoverSignals = 0;
    bool hoveredState = false;

    QWidget window;
    window.setWindowFlags(window.windowFlags() | Qt::Window | Qt::FramelessWindowHint);
    window.resize(420, 200);
    auto *bar = new winframeless::TitleBar(&window);
    auto *otherButton = new QWidget(bar);
    otherButton->setFixedSize(46, 32);
    static_cast<QHBoxLayout *>(bar->layout())->insertWidget(2, otherButton);
    auto *layout = new QVBoxLayout(&window);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(bar);
    layout->addStretch();

    auto *helper = winframeless::FramelessWindow::install(&window);
    helper->attach(bar);
    window.show();
    spinUntil([&window]() { return window.internalWinId() != 0; });
    layout->activate();
    QCoreApplication::processEvents();

    const HWND hwnd = reinterpret_cast<HWND>(window.internalWinId());
    QWidget *builtInMax = bar->maximizeButton();
    const QPoint builtInPos = builtInMax->mapTo(&window, builtInMax->rect().center());
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, builtInPos));
    check("rebind hover built-in initially hovered", bar->isMaximizeButtonHovered() ? 1 : 0, 1);

    helper->setMaximizeButton(otherButton);
    check("rebind hover helper button switched", helper->maximizeButton() == otherButton ? 1 : 0, 1);
    check("rebind hover clears built-in on switch", bar->isMaximizeButtonHovered() ? 0 : 1, 1);

    QObject::connect(helper, &winframeless::FramelessWindow::maximizeButtonHoverChanged,
                     &window, [&hoverSignals, &hoveredState](bool inside) {
        ++hoverSignals;
        hoveredState = inside;
    });

    const QPoint otherPos = otherButton->mapTo(&window, otherButton->rect().center());
    SendMessage(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(&window, otherPos));
    check("rebind hover other point is max hit", hitTest(&window, otherPos), HTMAXBUTTON);
    check("rebind hover signal emitted on other",
          (hoveredState && hoverSignals == 1) ? 1 : 0, 1);
    check("rebind hover built-in not lit by other", bar->isMaximizeButtonHovered() ? 0 : 1, 1);
}

void runOptionsScenario()
{
    // 选项类 API 的取值与边界：这些接口不依赖原生窗口，可在非显示状态下验证。
    QWidget optionsWindow;
    winframeless::FramelessWindow optionsHelper(&optionsWindow);

    check("default resizable", optionsHelper.isResizable() ? 1 : 0, 1);
    check("default aero", optionsHelper.isAeroEnabled() ? 1 : 0, 1);
    check("default auto drag", optionsHelper.autoDetectDragWidgets() ? 1 : 0, 1);

    optionsHelper.setResizable(false);
    check("resizable getter", optionsHelper.isResizable() ? 0 : 1, 1);
    optionsHelper.setAeroEnabled(false);
    check("aero getter", optionsHelper.isAeroEnabled() ? 0 : 1, 1);
    optionsHelper.setResizable(true);
    optionsHelper.setAeroEnabled(true);

    // 非法规格钳到 1，避免零宽命中区让边缘缩放完全失效。
    optionsHelper.setResizeBorderWidth(0);
    check("border width clamps option", optionsHelper.resizeBorderWidth(), 1);
    optionsHelper.setResizeBorderWidth(12);
    check("border width settable", optionsHelper.resizeBorderWidth(), 12);

    // 显式设置内容边距即视为新的基线；未最大化时不存在边框补偿，
    // helper 的边距视图应与宿主 QWidget 完全一致。
    optionsHelper.setContentsMargins(5, 6, 7, 8);
    check("owner margins applied",
          optionsWindow.contentsMargins() == QMargins(5, 6, 7, 8) ? 1 : 0, 1);
    check("contents margins getter",
          optionsHelper.contentsMargins() == QMargins(5, 6, 7, 8) ? 1 : 0, 1);

    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
    optionsHelper.getContentsMargins(&left, &top, &right, &bottom);
    check("get contents margins",
          (left == 5 && top == 6 && right == 7 && bottom == 8) ? 1 : 0, 1);
    check("contents rect matches owner",
          optionsHelper.contentsRect() == optionsWindow.contentsRect() ? 1 : 0, 1);

    optionsHelper.setContentsMargins(1, 2, 3, 4);
    check("contents margins int overload",
          optionsHelper.contentsMargins() == QMargins(1, 2, 3, 4) ? 1 : 0, 1);
}

void runDialogScenario()
{
    // QDialog：install() 不再追加 Qt::Window（它本来就是顶层窗口）；
    // 固定尺寸 + 仅关闭键的标题栏是对话框最常见的组合。
    QDialog dialog;
    auto *dialogHelper = winframeless::FramelessWindow::install(&dialog);
    check("install on dialog", dialogHelper != nullptr ? 1 : 0, 1);
    check("dialog is frameless",
          (dialog.windowFlags() & Qt::FramelessWindowHint) ? 1 : 0, 1);
    check("install null returns null",
          winframeless::FramelessWindow::install(nullptr) == nullptr ? 1 : 0, 1);

    auto *dialogBar = new winframeless::TitleBar(&dialog);
    dialogBar->setMinimizeButtonVisible(false);
    dialogBar->setMaximizeButtonVisible(false);
    dialogHelper->setResizable(false);
    dialogHelper->attach(dialogBar);

    auto *dialogLayout = new QVBoxLayout(&dialog);
    dialogLayout->setContentsMargins(0, 0, 0, 0);
    dialogLayout->addWidget(dialogBar);
    dialogLayout->addStretch();
    dialog.setFixedSize(360, 200);
    dialog.show();
    spinUntil([&dialog]() { return dialog.internalWinId() != 0; });

    check("dialog bar max disabled", dialogBar->isMaximizeEnabled() ? 0 : 1, 1);
    // 用 isHidden() 而不是 isVisible()：后者要求整条父链已映射，show() 之后
    // processEvents() 不保证完成映射，窗口管理器繁忙时会偶发返回 false，
    // 让这三条断言随机失败。这里验证的是"是否被显式隐藏"，与映射时序无关。
    check("dialog bar max hidden", dialogBar->maximizeButton()->isHidden() ? 1 : 0, 1);
    check("dialog bar min hidden", dialogBar->minimizeButton()->isHidden() ? 1 : 0, 1);
    check("dialog bar close visible", dialogBar->closeButton()->isHidden() ? 0 : 1, 1);
    dialog.close();
}

} // namespace
#endif

int main(int argc, char *argv[])
{
#ifndef Q_OS_WIN
    Q_UNUSED(argc)
    Q_UNUSED(argv)
    std::printf("SKIP: WinFrameless 仅在 Windows 上生效\n");
    return 0;
#else
    QApplication app(argc, argv);

    runHitTestingScenario();
    runOverlayScenario();
    runBuiltInButtonDeletionScenario();
    runLabelChangeScenario();
    runMarkdownLabelScenario();
    runInstallLifecycleScenario(app);
    runFullscreenScenario(app);
    runDestructorScenario();
    runMinimizedRestoreScenario();
    runInstallContractScenario();
    runTitleBarScenario();
    runHoverDeleteReentrancyScenario();
    runHoverDeleteEventScenario();
    runNativeStyleAndSetterDeleteScenario();
    runRebindTitleBarHoverScenario();
    runOptionsScenario();
    runDialogScenario();

    std::printf("%s (%d failure)\n", g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
#endif
}
