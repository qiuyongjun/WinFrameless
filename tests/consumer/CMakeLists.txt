cmake_minimum_required(VERSION 3.16)
project(WinFramelessConsumer LANGUAGES CXX)

# 模拟只拿到安装包的外部工程：不引用源码树，只通过 find_package 使用
# 导出的目标与安装的头文件。由 CI 在 cmake --install 之后构建。
find_package(WinFrameless REQUIRED)

add_executable(WinFramelessConsumer main.cpp)
target_link_libraries(WinFramelessConsumer PRIVATE WinFrameless::WinFrameless)
