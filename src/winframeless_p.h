#ifndef WINFRAMELESS_P_H
#define WINFRAMELESS_P_H

#include "winframeless.h"

#include <QString>

namespace winframeless {

// 标题栏内部状态独立于公开类布局，方便扩展接线和命中规则。
struct FramelessWindow::TitleBarState
{
    QMetaObject::Connection hoverConnection;
    QMetaObject::Connection maximizeConnection;
    QMetaObject::Connection buttonDestroyedConnection;
    bool automaticButton = false;

    // 鼠标移动通常会反复命中同一标签，保留最近一次解析结果即可。
    QString linkText;
    Qt::TextFormat linkFormat = Qt::PlainText;
    bool hasLink = false;
};

} // namespace winframeless

#endif // WINFRAMELESS_P_H
