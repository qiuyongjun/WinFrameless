# 由根 CMakeLists 通过 add_subdirectory(tests) 引入。
add_executable(WinFramelessTests main.cpp)
target_link_libraries(WinFramelessTests PRIVATE WinFrameless::WinFrameless)
winframeless_copy_runtime_deps(WinFramelessTests)

# 公开头文件带 UTF-8 BOM，/utf-8 只能是 PRIVATE：传给消费端会把 GBK 编码的消费端源码
# 按 UTF-8 解析，破坏其中的 QStringLiteral 并触发 C4828（/WX 下直接报错）。
get_target_property(_wf_interface_opts WinFrameless INTERFACE_COMPILE_OPTIONS)
if(_wf_interface_opts)
    foreach(_opt IN LISTS _wf_interface_opts)
        if(_opt MATCHES "utf-8")
            message(FATAL_ERROR "WinFrameless 不得向消费端传递 /utf-8：${_opt}")
        endif()
    endforeach()
endif()

add_test(NAME winframeless-tests COMMAND WinFramelessTests)

if(WINFRAMELESS_INSTALL)
    add_test(NAME winframeless-package-version COMMAND ${CMAKE_COMMAND}
        "-DVERSION_FILE=${CMAKE_CURRENT_BINARY_DIR}/../src/WinFramelessConfigVersion.cmake"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/check_package_version.cmake")
endif()

# 同一套断言在 150%/200% 缩放下重跑：物理像素→逻辑坐标的取整错误只在
# 非整数缩放下暴露（200% 时客户区最后一个物理像素会落到窗口外），
# 100% 缩放的常规轮次覆盖不到。PassThrough 保证 DPR 就是设定的倍数。
foreach(_scale 1.5 2)
    string(REPLACE "." "-" _suffix "${_scale}")
    add_test(NAME winframeless-tests-scale-${_suffix} COMMAND WinFramelessTests)
    set_tests_properties(winframeless-tests-scale-${_suffix} PROPERTIES
        ENVIRONMENT
        "QT_SCALE_FACTOR=${_scale};QT_SCALE_FACTOR_ROUNDING_POLICY=PassThrough;QT_ENABLE_HIGHDPI_SCALING=1")
endforeach()
