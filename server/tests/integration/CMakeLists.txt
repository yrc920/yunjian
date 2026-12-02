# 集成测试编译一个共享协议客户端。进程复用测试账号，因此同一时间不并行修改账号状态。

add_library(yunjian_test_client STATIC TestClient.cpp TestClient.h)
target_include_directories(yunjian_test_client PRIVATE
    "${PROJECT_SOURCE_DIR}/common"
    "${PROJECT_SOURCE_DIR}/services")
target_link_libraries(yunjian_test_client PUBLIC Boost::headers JsonCpp::JsonCpp)
if(WIN32)
    target_link_libraries(yunjian_test_client PUBLIC ws2_32)
endif()

function(yunjian_integration_test NAME SERVICE)
    yunjian_server_test(${NAME} integration test_${NAME}.cpp)
    target_include_directories(yunjian_test_${NAME} PRIVATE
        "${PROJECT_SOURCE_DIR}/common"
        "${PROJECT_SOURCE_DIR}/services/${SERVICE}")
    target_link_libraries(yunjian_test_${NAME} PRIVATE yunjian_test_client)
    set_tests_properties(server.integration.${NAME} PROPERTIES RESOURCE_LOCK yunjian_test_accounts)
endfunction()

yunjian_integration_test(chat_flow ChatServer)
yunjian_integration_test(group_flow ChatServer)
yunjian_integration_test(resource_flow ResourceServer)
