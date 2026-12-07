# 单元测试直接覆盖数据校验和帧编解码，无需启动数据库或服务监听器。

set(chat_server "${PROJECT_SOURCE_DIR}/services/ChatServer")
set(resource_server "${PROJECT_SOURCE_DIR}/services/ResourceServer")

yunjian_server_test(request_validation unit test_request_validation.cpp)
target_include_directories(yunjian_test_request_validation PRIVATE
    "${chat_server}" "${PROJECT_SOURCE_DIR}/common")
target_link_libraries(yunjian_test_request_validation PRIVATE JsonCpp::JsonCpp)

yunjian_server_test(protocol_limits unit
    test_protocol_limits.cpp "${chat_server}/protocol/MsgNode.cpp")
target_include_directories(yunjian_test_protocol_limits PRIVATE "${chat_server}")
target_link_libraries(yunjian_test_protocol_limits PRIVATE yunjian_common)

yunjian_server_test(resource_frame unit test_resource_frame.cpp)
target_include_directories(yunjian_test_resource_frame PRIVATE
    "${resource_server}" "${PROJECT_SOURCE_DIR}/common")
target_link_libraries(yunjian_test_resource_frame PRIVATE JsonCpp::JsonCpp)
