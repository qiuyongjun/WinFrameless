# 由根 CMakeLists 通过 add_subdirectory(tests) 引入。
add_executable(WinFramelessTests main.cpp)
target_link_libraries(WinFramelessTests PRIVATE WinFrameless::WinFrameless)
winframeless_copy_runtime_deps(WinFramelessTests)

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
