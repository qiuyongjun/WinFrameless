include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# file(READ) 不会自动追踪配置依赖，仅修改版本头时也要重新生成包版本。
set(_version_header "${CMAKE_CURRENT_SOURCE_DIR}/winframeless.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_version_header}")
file(READ "${_version_header}" WINFRAMELESS_HEADER)
foreach(_part MAJOR MINOR PATCH)
    string(REGEX MATCH "#define WINFRAMELESS_VERSION_${_part} ([0-9]+)"
           _match "${WINFRAMELESS_HEADER}")
    set(WINFRAMELESS_VERSION_${_part} "${CMAKE_MATCH_1}")
endforeach()
set(WINFRAMELESS_VERSION
    "${WINFRAMELESS_VERSION_MAJOR}.${WINFRAMELESS_VERSION_MINOR}.${WINFRAMELESS_VERSION_PATCH}")

# Qt 主版本选择：默认 AUTO——优先复用宿主工程已经找到的 Qt，避免同一工程
# 重新探测到另一主版本后把两套 Qt 链进同一个二进制；没有宿主 Qt 时优先 Qt 6。
# 机器上同时装有多套 Qt（例如 PATH 里是 Qt 6、CMAKE_PREFIX_PATH 指向 Qt 5）时，
# AUTO 仍可能选到非预期的版本，用 -DWINFRAMELESS_QT_VERSION=5/6 显式固定。
set(WINFRAMELESS_QT_VERSION "AUTO" CACHE STRING
    "Qt major version used to build WinFrameless: AUTO, 5 or 6")
set_property(CACHE WINFRAMELESS_QT_VERSION PROPERTY STRINGS AUTO 5 6)
if(NOT WINFRAMELESS_QT_VERSION MATCHES "^(AUTO|5|6)$")
    message(FATAL_ERROR
        "WINFRAMELESS_QT_VERSION 必须是 AUTO、5 或 6，当前为 '${WINFRAMELESS_QT_VERSION}'")
endif()

if(WINFRAMELESS_QT_VERSION STREQUAL "AUTO")
    if(TARGET Qt6::Widgets)
        set(WINFRAMELESS_QT_TARGET Qt6::Widgets)
    elseif(TARGET Qt5::Widgets)
        set(WINFRAMELESS_QT_TARGET Qt5::Widgets)
    endif()
else()
    # 宿主工程已使用另一主版本时不能继续：两套 Qt 不能链进同一个二进制。
    if(TARGET Qt6::Widgets AND NOT WINFRAMELESS_QT_VERSION STREQUAL "6")
        message(FATAL_ERROR
            "宿主工程已使用 Qt 6，与 WINFRAMELESS_QT_VERSION=${WINFRAMELESS_QT_VERSION} 冲突")
    endif()
    if(TARGET Qt5::Widgets AND NOT WINFRAMELESS_QT_VERSION STREQUAL "5")
        message(FATAL_ERROR
            "宿主工程已使用 Qt 5，与 WINFRAMELESS_QT_VERSION=${WINFRAMELESS_QT_VERSION} 冲突")
    endif()
    if(TARGET Qt${WINFRAMELESS_QT_VERSION}::Widgets)
        set(WINFRAMELESS_QT_TARGET Qt${WINFRAMELESS_QT_VERSION}::Widgets)
    endif()
endif()

if(NOT WINFRAMELESS_QT_TARGET)
    if(WINFRAMELESS_QT_VERSION STREQUAL "AUTO")
        find_package(Qt6 COMPONENTS Widgets QUIET)
        if(Qt6_FOUND)
            set(WINFRAMELESS_QT_TARGET Qt6::Widgets)
        else()
            find_package(Qt5 5.9 REQUIRED COMPONENTS Widgets)
            set(WINFRAMELESS_QT_TARGET Qt5::Widgets)
        endif()
    else()
        if(WINFRAMELESS_QT_VERSION STREQUAL "5")
            find_package(Qt5 5.9 REQUIRED COMPONENTS Widgets)
        else()
            find_package(Qt6 REQUIRED COMPONENTS Widgets)
        endif()
        set(WINFRAMELESS_QT_TARGET Qt${WINFRAMELESS_QT_VERSION}::Widgets)
    endif()
endif()

if(WINFRAMELESS_QT_TARGET STREQUAL "Qt6::Widgets")
    set(WINFRAMELESS_QT_MAJOR 6)
else()
    set(WINFRAMELESS_QT_MAJOR 5)
endif()

# Qt 的 imported target 只在 find_package 所在的目录可见，示例目录拿不到
# TARGET Qt6::Widgets；用 cache 变量把主版本传出去。
set(WINFRAMELESS_QT_MAJOR ${WINFRAMELESS_QT_MAJOR} CACHE INTERNAL "Qt major version used by WinFrameless" FORCE)

# 安装规则只在顶层工程默认开启：被 add_subdirectory / FetchContent 引入时，
# 消费方的 cmake --install 不应该顺带把本库装进它自己的安装树。
option(WINFRAMELESS_INSTALL "Generate install rules for WinFrameless"
       ${WINFRAMELESS_IS_TOP_LEVEL})

# 不写死 STATIC：尊重标准的 BUILD_SHARED_LIBS，需要 DLL 的接入方无需改源码。
add_library(WinFrameless
    winframeless.cpp
    winframeless_hittest.cpp
    winframeless_margins.cpp
    winframeless_native.cpp
    winframeless.h
    winframeless_p.h
    winframeless_export.h
    winframeless_titlebar.cpp
    winframeless_titlebar.h
)
add_library(WinFrameless::WinFrameless ALIAS WinFrameless)

# 动态库需要显式导出符号：PUBLIC 的定义会随导出目标传给消费方，
# 让公开头文件在接入端展开为 Q_DECL_IMPORT。
if(BUILD_SHARED_LIBS)
    target_compile_definitions(WinFrameless PRIVATE WINFRAMELESS_LIBRARY)
    target_compile_definitions(WinFrameless PUBLIC WINFRAMELESS_SHARED)
endif()

target_compile_features(WinFrameless PUBLIC cxx_std_11)
set_target_properties(WinFrameless PROPERTIES
    CXX_EXTENSIONS OFF
    AUTOMOC ON
)

target_link_libraries(WinFrameless PUBLIC ${WINFRAMELESS_QT_TARGET})

if(WIN32)
    # comctl32 提供 SetWindowSubclass/DefSubclassProc（窗口过程子类链）。
    target_link_libraries(WinFrameless PRIVATE dwmapi user32 comctl32)
endif()

# 库自身源码含 UTF-8 中文注释，避免 MSVC 按本地代码页解析。/utf-8 必须保持 PRIVATE：
# 公开头文件均带 UTF-8 BOM（MSVC 按文件识别），若 PUBLIC 传递 /utf-8，会把 GBK 编码的
# 消费端源码按 UTF-8 解析，导致其中 QStringLiteral 中文变乱码并触发 C4828（/WX 下报错）。
if(MSVC)
    target_compile_options(WinFrameless PRIVATE /utf-8)
elseif(MINGW)
    target_compile_options(WinFrameless PRIVATE
        -finput-charset=UTF-8 -fexec-charset=UTF-8)
endif()

# 告警只作用于库自身，不污染接入方：Win32 位运算与 DPI 换算是隐式转换问题
# 的高发区，CI 日志里的编译告警是最便宜的防线。
if(MSVC)
    target_compile_options(WinFrameless PRIVATE /W4)
else()
    target_compile_options(WinFrameless PRIVATE -Wall -Wextra)
endif()

# 构建树与安装树使用同一个包含写法：#include <winframeless.h>
target_include_directories(WinFrameless PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if(WINFRAMELESS_INSTALL)
    install(TARGETS WinFrameless
        EXPORT WinFramelessTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    install(FILES winframeless.h winframeless_export.h winframeless_titlebar.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    install(EXPORT WinFramelessTargets
        FILE WinFramelessTargets.cmake
        NAMESPACE WinFrameless::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/WinFrameless
    )

    configure_package_config_file(
        WinFramelessConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/WinFramelessConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/WinFrameless
    )

    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/WinFramelessConfigVersion.cmake
        VERSION ${WINFRAMELESS_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/WinFramelessConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/WinFramelessConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/WinFrameless
    )

    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE
        DESTINATION ${CMAKE_INSTALL_DATADIR}/WinFrameless
    )
endif()
