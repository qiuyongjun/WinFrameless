cmake_minimum_required(VERSION 3.16)
project(WinFramelessConsumer LANGUAGES CXX)

# 模拟只拿到安装包的外部工程：不引用源码树，只通过 find_package 使用
# 导出的目标与安装的头文件。由 CI 在 cmake --install 之后构建。
find_package(WinFrameless REQUIRED)

add_executable(WinFramelessConsumer main.cpp)
target_link_libraries(WinFramelessConsumer PRIVATE WinFrameless::WinFrameless)

# 导出的目标同样不得传递 /utf-8；公开头文件与本文件均带 BOM，消费端无需 /utf-8。
get_target_property(WF_INTERFACE_OPTS WinFrameless::WinFrameless INTERFACE_COMPILE_OPTIONS)
if(WF_INTERFACE_OPTS)
    foreach(_opt IN LISTS WF_INTERFACE_OPTS)
        if(_opt MATCHES "utf-8")
            message(FATAL_ERROR "导出的 WinFrameless 目标不得传递 /utf-8：${_opt}")
        endif()
    endforeach()
endif()
