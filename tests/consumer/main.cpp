#include <winframeless.h>
#include <winframeless_titlebar.h>

#include <QApplication>
#include <QWidget>

// 本文件保留 UTF-8 BOM：配合公开头文件自身的 BOM，验证消费端无需 /utf-8 即可在 CP936 下编译。
// 编译与链接即可证明安装树完整：公开头文件齐全、导出目标可链接。
// 不在 CI 中运行，避免共享库构建还要处理运行期 DLL 搜索路径。
int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    QWidget window;
    auto *helper = winframeless::FramelessWindow::install(&window);
    if (!helper)
        return 1;

    auto *bar = new winframeless::TitleBar(&window);
    helper->attach(bar);

    window.resize(320, 200);
    window.show();
    return 0;
}
