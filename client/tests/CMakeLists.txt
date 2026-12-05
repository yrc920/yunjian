# 缓存和时间线测试分成两个进程；时间线使用 Qt 离屏输出，不需要用户登录。

find_package(Qt6 6.8 REQUIRED COMPONENTS Test)

add_executable(yunjian_test_local_store
    local_store_test.cpp
    ../bridge/models/conversationmodel.cpp
    ../bridge/models/conversationfiltermodel.cpp)
target_link_libraries(yunjian_test_local_store PRIVATE yunjian_core Qt6::Test Qt6::Qml)
add_test(NAME client.unit.local_store COMMAND yunjian_test_local_store)
set_tests_properties(client.unit.local_store PROPERTIES LABELS unit TIMEOUT 30)

add_executable(yunjian_test_chat_timeline chat_timeline_test.cpp)
target_link_libraries(yunjian_test_chat_timeline PRIVATE Qt6::Quick Qt6::Test)
target_compile_definitions(yunjian_test_chat_timeline PRIVATE
    YUNJIAN_TIMELINE_FILE="${PROJECT_SOURCE_DIR}/qml/chat/ChatTimeline.qml")
add_test(NAME client.ui.chat_timeline COMMAND yunjian_test_chat_timeline)
set_tests_properties(client.ui.chat_timeline PROPERTIES
    LABELS ui TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
