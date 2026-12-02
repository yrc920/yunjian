# 单元测试可以直接执行，协议集成测试依赖事先启动的一套本地服务。

function(yunjian_server_test NAME LAYER)
    set(target "yunjian_test_${NAME}")
    add_executable(${target} ${ARGN})
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/tests")
    add_test(NAME server.${LAYER}.${NAME} COMMAND ${target})
    set_tests_properties(server.${LAYER}.${NAME} PROPERTIES LABELS ${LAYER} TIMEOUT 45)
endfunction()

add_subdirectory(unit)

option(YUNJIAN_ENABLE_INTEGRATION_TESTS "在专用本地服务栈上运行协议集成测试" OFF)
if(YUNJIAN_ENABLE_INTEGRATION_TESTS)
    add_subdirectory(integration)
endif()
