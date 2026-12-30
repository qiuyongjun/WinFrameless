# 更新日志

本项目遵循 [语义化版本](https://semver.org/lang/zh-CN/)。

## [Unreleased]

### 修复

- 最大化按钮悬停期间调用 `setResizable` / `setAeroEnabled` / `setMaximizeButton` /
  `setTitleBar` / `attach`，或触发窗口隐藏（`QEvent::Hide`）、状态变化
  （`handleWindowStateChange`）、禁用最大化时的同步 `SC_RESTORE` 还原时，若外部
  回调（悬停信号槽或 `nativeEvent`）同步销毁 helper，公开接口与事件过滤器在返回后
  不再读写已释放对象或重新挂回原生窗口钩子；补充 `QPointer` 生命周期守卫与回归断言
  （含 ASan 反向验证）
- 补齐其余同步原生/Qt 消息路径销毁 helper 的重入守卫：`applyNativeStyle()` 在
  `SetWindowPos(SWP_FRAMECHANGED)` 同步派发消息后先校验 `this` 与宿主仍存活；
  `setResizable` / `setAeroEnabled` 尾部的 `setWindowFlags`（`WinIdChange`）与
  `setEnabled`（`EnabledChange`）回调中销毁 helper 时立即停止后续操作，避免
  use-after-free 或重新挂回原生窗口钩子
- 修复内置 `TitleBar` 的最大化按钮改绑为其他控件（`setMaximizeButton` / `attach`
  两参形式）后，悬停信号仍点亮内置最大化按钮的问题：仅当当前最大化按钮仍是该内置
  按钮时才同步 `TitleBar` 的悬停镜像
- 修复 MSVC 中文代码页（CP936）+ Qt 5 下 `find_package` / `add_subdirectory`
  消费端未显式开启 `/utf-8` 时，公开头文件中文注释被按 GBK 误读导致 `C1070` /
  `C1020` 编译失败：`winframeless_export.h` 与 `winframeless_titlebar.h` 补齐
  UTF-8 BOM（三个公开头文件均带 BOM，MSVC 按文件识别编码），库自身 `/utf-8` 保持
  `PRIVATE`，不向消费端传递 `/utf-8` 以免破坏 GBK 编码的消费端源码中的
  `QStringLiteral` 或触发 `C4828`；并在文档中写明「直接复制源码」的编码设置方法

## [1.5.3] - 2026-12-17

### 修复

- 最小化状态下关闭可缩放或 Aero 后不再把窗口从任务栏弹出；用户从任务栏还原时
  系统按最小化前的记忆恢复成最大化，库通过 `WM_SIZE` 守卫异步撤销，避免停在
  已移除 `WS_MAXIMIZEBOX` 的最大化状态
- `TitleBar` 的最小化/关闭键补齐与最大化键相同的销毁防护：单独销毁后可见性与
  状态接口安全返回，不再悬空访问
- 窗口隐藏时复位最大化按钮悬停与非客户区鼠标跟踪登记，重新显示不再残留高亮
- Qt 5.9 + MSVC Release 构建下构造函数中的 `Q_ASSERT` 在 `QT_NO_DEBUG` 下展开
  触发 C4127 告警，现仅在调试构建启用断言

### 文档与测试

- 参考文档 API 一览补充 `setMaximizeButton()`、`autoDetectDragWidgets()` 与
  `TitleBar` 悬停状态接口，并说明主版本校验只在 MSVC 矩阵执行
- 标题栏悬停回归断言在发送消息前强制布局并现算坐标，修复 200% 缩放下的偶发偏移
- 回归清单新增"最大化 → 最小化 → 关闭可缩放 → 还原"条目

## [1.5.2] - 2026-12-14

### 修复

- 修复部分 Windows 环境下最大化时四边各少补偿 1 像素的问题。现在按窗口实际超出工作区的距离逐边计算，切换 DPI 后重新校准。
- 遮罩覆盖标题栏时不再误触拖动或最大化。更换标题栏保留接入方的信号连接和手动指定的按钮，移除旧栏自动注册的按钮。
- 最大化按钮被销毁或在松手回调中卸载窗口助手时，及时释放鼠标捕获并清除按压和悬停状态。
- 修复标题栏输入控件被误判为拖动区、字体变化后标题省略位置未更新的问题。
- 修复增量构建时 CMake 安装包版本可能落后于头文件的问题，兼容未定义 `WM_DPICHANGED` 的旧版 MinGW 头文件。

### 接入与测试

- 原生消息、命中测试和边距处理已拆分，公开 API 不变。CMake 和 qmake 已更新，直接复制源码的项目请同步整个 `src/` 目录并将新增的三个 `.cpp` 文件加入构建。
- 缓存标题栏标签的链接解析结果，增加四边补偿、遮罩、按钮销毁和包版本回归测试。Windows CI 新增 Qt 5.9 和 MinGW 覆盖。

## [1.5.1] - 2026-12-08

### 修复

- 非 Windows 平台编译失败：`handleWindowStateChange()` 在平台宏之外引用
  Windows 专用成员，Linux/macOS 构建报成员未声明；该逻辑补上 `Q_OS_WIN` 条件
- 标题栏中 `Qt::MarkdownText` 格式的 `QLabel` 含链接时不再被自动拖动判为
  `HTCAPTION`：锚点检测与 QLabel 渲染走同一 `setMarkdown` 入口，Qt 5.14
  以下不支持 Markdown 文本，保持原有行为
- 参考文档"直接复制源码"接入遗漏 `comctl32`：`SetWindowSubclass` 等窗口
  子类化 API 需要显式链接，否则链接期报未解析外部符号

### 变更

- 最大化边框补偿的维护收敛到 `syncMargins()` 单一入口：样式应用、`WM_SIZE`、
  `WM_DPICHANGED` 与窗口状态变化统一按原生 zoom 状态与 Qt 全屏状态判定，
  不再由各调用方分别推导
- 测试补充 Markdown 标题链接与纯文本标签的命中断言；Windows 专用辅助函数
  收入平台宏，供非 Windows 编译检查使用

### 构建

- CI 增加 Ubuntu + Qt 6 编译作业：构建库、测试与示例并跑 ctest（非 Windows
  上测试进程自行跳过），持续保证非 Windows 平台可编译

## [1.5.0] - 2026-12-07

### 修复

- 最大化按钮悬停高亮可能残留：非客户区未调用 `TrackMouseEvent`，系统不会投递
  `WM_NCMOUSELEAVE`，指针直接移出窗口后无法清除悬停态
- `Windows.h`、`dwmapi.h`、`windowsx.h` 移出 `namespace winframeless`，避免 Win32
  声明被包进命名空间后与同编译单元的其它头文件冲突
- `.pri` 按 Qt 主版本选择 C++ 标准，避免 Qt 6 宿主工程被降级到 C++11
- `TitleBar` 被重新设置父窗口后，最大化字形与宿主状态同步失效
- `install()` 在可见窗口已有实例但缺少无边框标志时改为 fail-closed 返回 `nullptr`，
  与"窗口已显示不改标志"的契约一致
- 明确 helper 的 QObject 持有语义与栈对象生命周期限制
- 最大化按钮延时切换改用 `QPointer` 守卫，helper 先于按钮销毁时不再悬空访问
- 最大化按钮在按钮销毁或 helper 析构时复位按压、捕获与悬停状态
- `FramelessWindow` 析构时不再发出 `maximizeButtonHoverChanged`：宿主先 `delete ui`
  再析构成员 helper 时，外部槽不会再访问已释放控件
- 命中测试坐标改为先 `ScreenToClient` 转为客户区物理像素、再按窗口 DPR 换算，
  修复窗口位于原点非零且缩放不同的副屏时拖动、边缘缩放与最大化按钮的命中偏移
- 物理像素→逻辑坐标改用向下取整：200% 缩放下客户区右侧/底部最后一个物理像素
  不再被四舍五入到窗口矩形之外，边缘缩放恢复命中
- CMake 新增 `WINFRAMELESS_QT_VERSION`（`AUTO`/`5`/`6`）：显式指定 Qt 5 时
  不再被机器上的 Qt 6 抢占，CI 校验实际解析的主版本
- 发布流程先复用 Windows CI：同一提交的构建与测试全部通过后才创建 Release，
  并校验 tag、头文件与 CHANGELOG 的版本号一致
- 最大化边距的物理→逻辑换算改用窗口实际 DPR，并在 `WM_DPICHANGED` 后按更新后的
  DPR 重算一次，修复 `QT_SCALE_FACTOR` 或 Qt 5 未开启高 DPI 缩放时内容被裁切或留白
- 隐藏的标题栏不再参与 `HTCAPTION` 命中，避免吞掉内容区点击
- `TitleBar` 自动图标改由宿主 `windowIconChanged` 驱动，传入空图标恢复自动模式
- 同步 `install()` 在可见窗口上的契约描述（头文件、README、参考文档）
- 原生窗口钩子改用 `SetWindowSubclass`：第三方在本库之后挂接窗口过程时，再次
  `apply()` 不再形成"本库→第三方→本库"的回调环；卸载时只摘除本库的登记，
  不再覆盖第三方后来挂接的过程
- 标题栏自动拖动不再接管允许鼠标选择文本或点击链接的 `QLabel`，标题栏内的
  可选文字与链接恢复可交互
- 更换标题栏时先复位旧 `TitleBar` 的悬停高亮再迁移连接，旧控件不再残留高亮
- 150% 等分数缩放下从最大化进入全屏会被 Qt 5 立即降为普通状态（模拟全屏的
  原生尺寸比物理屏幕多 1 像素，Qt 据此判定不在全屏）：全屏窗口的原生尺寸现在
  钳到显示器物理矩形；全屏期间也不再改动原生样式，开关在退出全屏后补应用

### 变更

- `FramelessWindow` 构造时即把 owner 设为 QObject 父对象，`install()` 与成员写法
  共用同一套持有语义；`install()` 可识别成员写法的实例，不再重复挂接
- `nativeEvent()` / `handleEvent()` / `handleWindowStateChange()` 标注为内部入口，
  库已自动接管，手动调用会重复处理
- 库自身开启 `/W4` 或 `-Wall -Wextra`；CI 增加 Qt 6 Debug 构建轮次
- 测试改用事件驱动等待，补充非客户区悬停清除、成员写法复用与生命周期断言，
  以及第三方钩子共存/卸载、交互标签、最大化边距补偿、全屏边距、全屏期间
  切换 Aero/可缩放与更换标题栏的回归断言
- ctest 增加 150%/200% 缩放轮次；命中断言补充直接按物理像素发送的四边、四角
  与窗口外坐标，覆盖客户区最后一个物理像素
- CI 增加安装后独立工程 `tests/consumer` 的 `find_package` 接入验证，该工程
  随仓库纳入版本控制

## [1.4.0] - 2026-11-30

### 新增

- GitHub Actions 发布流程：推送 `v*` tag 时自动从 CHANGELOG 生成 GitHub Release

### 变更

- `FramelessWindow::install()` 标记 `Q_REQUIRED_RESULT`，忽略返回值会在支持的编译器上产生警告
- 仓库更名为 WinFrameless，README 徽章、FetchContent 地址与文档链接同步更新

### 文档

- README 改为三步上手的引导式结构：引入库、窗口接线、运行；细节统一收进 `docs/reference.md`
- 明确自定义标题栏的按钮接线：最大化按钮需把 `clicked` 连接到 `toggleMaximized()`，
  最小化/关闭按普通控件连接
- 支持矩阵、接入方式、成员写法、TitleBar 使用细节、API、FAQ、构建选项归档到 `docs/reference.md`
- 明确非 Windows 平台的 `install()` 行为与标题栏交互控件的拖动规则

## [1.3.0] - 2026-11-30

### 新增

- `BUILD_SHARED_LIBS=ON` 支持：公开头文件通过 `WINFRAMELESS_EXPORT` 切换导入/导出声明，
  可以构建 DLL；静态库行为不变
- `WINFRAMELESS_INSTALL` 选项：安装规则默认只在顶层工程生成
- `examples/dialog`：固定尺寸 `QDialog` 示例（仅关闭键的标题栏）
- `CMakePresets.json`：`msvc` 预设，含 configure / build / test 三段

### 变更

- **构建行为**：`add_subdirectory` / FetchContent 接入时默认不再注册 `install()` 规则，
  不再把本库装进消费方的安装树；需要时显式 `-DWINFRAMELESS_INSTALL=ON`
- `CMakePresets.json` 要求 CMake 3.21+（工程本身仍为 3.16+）
- CI 的 configure/build/test 改走 `msvc` 预设，与本地共用一条配置路径；
  构建失败时仍把错误行输出为 annotation

### 修复

- 共享库构建下示例与测试启动即失败（`0xc0000135`，状态码含义为找不到 DLL）：
  构建后把 `WinFrameless.dll` 拷到各可执行文件目录；CI 增加一轮 `BUILD_SHARED_LIBS=ON`
- README 接入示例补 `install()` 判空：窗口已显示时 `install()` 返回 `nullptr`，
  原示例直接解引用会崩溃
- 英文 README 兼容性表格表头错位：`Windows` → `Window types`
- 移除误入库的 `aqtinstall.log`，`.gitignore` 增加 `*.log`

## [1.2.0] - 2026-11-30

### 新增

- `TitleBar::setMinimizeButtonVisible()` / `setMaximizeButtonVisible()` / `setCloseButtonVisible()`：
  固定尺寸的对话框可以只保留关闭键
- `TitleBar::setMaximizeEnabled()`：置灰最大化按钮；窗口不可最大化（关闭可缩放或 Aero）时
  由 `FramelessWindow` 自动同步，不再留下点不动的死键
- 三个标题栏按钮补充无障碍名称

### 构建

- 演示程序的 `ui_*.h` 改为 `qt5_wrap_ui` / `qt6_wrap_ui` 显式生成，修复 CMake 4 + Qt5 下
  AUTOUIC 不生成头文件导致的构建失败
- CI 改用 Ninja 单配置生成器；构建失败时把错误行输出为 annotation

## [1.1.0] - 2026-11-30

### 新增

- `winframeless::TitleBar`：开箱可用的标题栏，含图标、标题、最小化/最大化/关闭三键、
  悬停反馈与最大化字形同步；颜色取自 `QPalette`，深色标题栏无需样式表
- `FramelessWindow::install(window)`：自动设置窗口标志并由窗口持有，重复调用幂等
- `WINFRAMELESS_VERSION` / `WINFRAMELESS_VERSION_CHECK(major, minor, patch)` 版本宏
- `titleBar()` / `maximizeButton()` / `resizeBorderWidth()` 读取接口
- `examples/minimal`：两行接入的可运行示例
- 根 `CMakeLists.txt`、`find_package(WinFrameless)` 导出包、ctest 接入

### 变更

- **破坏性**：库更名为 WinFrameless，类改为 `winframeless::FramelessWindow`，
  头文件改为 `winframeless.h`，qmake 入口改为 `src/winframeless.pri`
- `attach(titleBar)` 不再清空已设置的最大化按钮；只有 `attach(titleBar, nullptr)` 才清空
- CMake 优先复用宿主已找到的 Qt，避免 Qt 5 / Qt 6 混链

### 修复

- `install()` 在窗口已显示时 fail-closed，不再改标志导致窗口被隐藏
- 宿主绕过 helper 修改 `contentsMargins` 后，最大化还原不再用旧基线覆盖

## [1.0.0] - 2026-11-30

首个版本：Windows 下的 Qt 无边框窗口库，支持拖动、八向缩放、DWM 阴影、
Aero Snap、Win11 贴靠布局、最大化边距补偿与高 DPI 多屏。
