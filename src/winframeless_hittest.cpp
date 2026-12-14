#include "winframeless_p.h"

#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QTextBlock>
#include <QTextDocument>
#include <QWidget>

#ifdef Q_OS_WIN
#include <Windows.h>
#endif

namespace winframeless {
namespace {

#ifdef Q_OS_WIN
// 某个方向被固定尺寸锁定时，只保留另一方向的缩放命中。
FramelessWindow::NativeEventResult frameResizeHitCode(const QRect &windowRect,
                                                      int border,
                                                      bool resizeWidth,
                                                      bool resizeHeight,
                                                      const QPoint &pos)
{
    if (!windowRect.contains(pos))
        return 0;

    const int x = pos.x();
    const int y = pos.y();
    const bool left = x < border;
    const bool right = x >= windowRect.width() - border;
    const bool top = y < border;
    const bool bottom = y >= windowRect.height() - border;

    if (resizeWidth && resizeHeight) {
        if (left && top)
            return HTTOPLEFT;
        if (right && top)
            return HTTOPRIGHT;
        if (left && bottom)
            return HTBOTTOMLEFT;
        if (right && bottom)
            return HTBOTTOMRIGHT;
    }
    if (resizeWidth && left)
        return HTLEFT;
    if (resizeWidth && right)
        return HTRIGHT;
    if (resizeHeight && top)
        return HTTOP;
    if (resizeHeight && bottom)
        return HTBOTTOM;
    return 0;
}
#endif

// 按 Qt 实际解析的锚点判断，避免把普通标题识别成链接。
bool documentHasAnchor(const QTextDocument &doc)
{
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        for (QTextBlock::iterator it = block.begin(); !it.atEnd(); ++it) {
            if (it.fragment().charFormat().isAnchor())
                return true;
        }
    }
    return false;
}

// 即使输入控件被包在展示标签内，也要保留其交互。
bool isInteractiveWidget(const QWidget *widget)
{
    if (qobject_cast<const QAbstractButton *>(widget))
        return true;
    if (qobject_cast<const QLineEdit *>(widget))
        return true;
    if (qobject_cast<const QAbstractSpinBox *>(widget))
        return true;
    if (qobject_cast<const QComboBox *>(widget))
        return true;
    if (qobject_cast<const QAbstractSlider *>(widget))
        return true;
    if (qobject_cast<const QAbstractScrollArea *>(widget))
        return true;
    return widget->focusPolicy() != Qt::NoFocus;
}

} // namespace

// QLabel 没有文本变化信号，按文本和格式复用最近一次解析结果。
bool FramelessWindow::labelHasClickableLink(const QLabel *label) const
{
    const Qt::TextFormat format = label->textFormat();
    if (format == Qt::PlainText)
        return false;

    const QString text = label->text();
    TitleBarState &state = *m_titleBarState;
    if (state.linkFormat == format && state.linkText == text)
        return state.hasLink;

    state.linkText = text;
    state.linkFormat = format;
    state.hasLink = false;
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    if (format == Qt::MarkdownText) {
        QTextDocument doc;
        doc.setMarkdown(text);
        state.hasLink = documentHasAnchor(doc);
    } else
#endif
    if (text.contains(QLatin1String("<a"), Qt::CaseInsensitive)) {
        QTextDocument doc;
        doc.setHtml(text);
        state.hasLink = documentHasAnchor(doc);
    }
    return state.hasLink;
}

// 显式登记以控件身份为准，失效的 QPointer 不参与匹配。
bool FramelessWindow::isListedDragWidget(QWidget *widget) const
{
    for (const QPointer<QWidget> &item : m_dragWidgets) {
        if (item.data() == widget)
            return true;
    }
    return false;
}

// 显式登记优先，自动模式只接管没有鼠标交互的展示标签。
bool FramelessWindow::isDragWidget(QWidget *widget) const
{
    if (!widget)
        return false;

    for (QWidget *current = widget; current; current = current->parentWidget()) {
        if (isListedDragWidget(current))
            return true;
    }

    if (!m_autoDetectDragWidgets)
        return false;

    // 标题栏容器自身的焦点策略不影响其内部拖动区。
    for (QWidget *current = widget; current && current != m_titleBar.data();
         current = current->parentWidget()) {
        if (isInteractiveWidget(current))
            return false;
    }

    for (QWidget *current = widget; current; current = current->parentWidget()) {
        if (QLabel *label = qobject_cast<QLabel *>(current)) {
            const Qt::TextInteractionFlags flags = label->textInteractionFlags();
            if (flags.testFlag(Qt::TextSelectableByMouse))
                return false;
            if (flags.testFlag(Qt::LinksAccessibleByMouse)
                    && labelHasClickableLink(label)) {
                return false;
            }
            return true;
        }
    }
    return false;
}

// 按钮内的图标和文字也算命中，被其他控件盖住的区域不算。
bool FramelessWindow::isMaximizeButtonHit(QWidget *hit) const
{
    QWidget *button = m_maximizeButton.data();
    return hit && button && button->isEnabled() && button->isVisible()
            && button->window() == m_owner.data()
            && (hit == button || button->isAncestorOf(hit));
}

// 按住期间遮罩可能出现，松手时必须重新检查最上层控件。
bool FramelessWindow::isMaximizeButtonPoint(const QPoint &windowPos) const
{
    if (!canMaximize() || !m_owner || !m_maximizeButton || !m_owner->rect().contains(windowPos))
        return false;
    QWidget *hit = m_owner->childAt(windowPos);
    return isMaximizeButtonHit(hit ? hit : m_owner.data());
}

#ifdef Q_OS_WIN
// 保留原生缩放边缘的优先级，其他区域按宿主控件的层叠顺序判断。
bool FramelessWindow::hitTestNonClientArea(const QPoint &localPos,
                                           NativeEventResult *result) const
{
    if (m_resizable && !m_owner->isMaximized() && !m_owner->isFullScreen()) {
        const bool resizeWidth = m_owner->minimumWidth() != m_owner->maximumWidth();
        const bool resizeHeight = m_owner->minimumHeight() != m_owner->maximumHeight();
        const NativeEventResult hit = frameResizeHitCode(
                    m_owner->rect(), m_borderWidth, resizeWidth, resizeHeight,
                    localPos);
        if (hit) {
            *result = hit;
            return true;
        }
    }
    if (!m_owner->rect().contains(localPos))
        return false;

    // 从宿主查找会一并考虑父控件裁剪、遮挡和鼠标穿透属性。
    QWidget *hit = m_owner->childAt(localPos);
    if (!hit)
        hit = m_owner.data();
    if (canMaximize() && isMaximizeButtonHit(hit)) {
        *result = HTMAXBUTTON;
        return true;
    }

    QWidget *bar = m_titleBar.data();
    if (!bar || !bar->isVisible() || bar->window() != m_owner.data())
        return false;

    if (hit == bar || (bar->isAncestorOf(hit) && isDragWidget(hit))) {
        *result = HTCAPTION;
        return true;
    }
    return false;
}
#endif

} // namespace winframeless
