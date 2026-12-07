# C++ 核心库只加入业务、状态、存储和网络。界面与测试目标都可以链接这一份。

set(CORE_SOURCES
    core/log.cpp
    core/state/chatdata.cpp
    core/state/userdata.cpp
    core/state/usermgr.cpp
    core/state/contacts.cpp
    core/state/conversations.cpp
    core/state/groups.cpp
    core/state/resources.cpp
    core/store/localstore.cpp
    core/store/cachekey.cpp
    core/store/sqlite.cpp
    core/store/localstorecontacts.cpp
    core/store/localstoremessages.cpp
    core/store/autologinstore.cpp
    core/service/authservice.cpp
    core/service/sessionservice.cpp
    core/service/chatservice.cpp
    core/service/chathistory.cpp
    core/service/chatsend.cpp
    core/service/chattransfer.cpp
    core/service/groupservice.cpp
    core/service/friendservice.cpp
    core/service/profileservice.cpp
    core/service/fileservice.cpp
    core/timeformat.cpp
    core/videothumbnail.cpp
)

set(CORE_HEADERS
    core/config.h
    core/log.h
    core/singleton.h
    core/state/chatdata.h
    core/state/groupdata.h
    core/state/userdata.h
    core/state/usermgr.h
    core/store/localstore.h
    core/store/cachekey.h
    core/store/sqlite.h
    core/store/autologinstore.h
    core/service/authservice.h
    core/service/sessionservice.h
    core/service/chatservice.h
    core/service/groupservice.h
    core/service/friendservice.h
    core/service/profileservice.h
    core/service/fileservice.h
    core/timeformat.h
    core/videothumbnail.h
)

if(APPLE)
    list(APPEND CORE_SOURCES core/store/cachekey_mac.mm)
    set_source_files_properties(core/store/cachekey_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()

set(NETWORK_SOURCES
    network/httpmgr.cpp
    network/tcpmgr.cpp
    network/tcpthread.cpp
    network/filetcpmgr.cpp
    network/filetcpthread.cpp
)
set(NETWORK_HEADERS
    network/transferdata.h
    network/types.h
    network/httpmgr.h
    network/tcpmgr.h
    network/tcpthread.h
    network/filetcpmgr.h
    network/filetcpthread.h
)

add_library(yunjian_core STATIC
    ${CORE_SOURCES} ${CORE_HEADERS}
    ${NETWORK_SOURCES} ${NETWORK_HEADERS}
)

# SQLite 的合并源码只供存储层使用，编进核心库。加密、临时库和扩展配置只作用于这个 C 文件。
set(sqlite_source third_party/sqlite3mc/sqlite3mc_amalgamation.c)
set_source_files_properties(${sqlite_source} PROPERTIES
    COMPILE_DEFINITIONS "CODEC_TYPE=CODEC_TYPE_CHACHA20;SQLITE_OMIT_LOAD_EXTENSION;SQLITE_TEMP_STORE=3"
    SKIP_AUTOGEN ON)
target_sources(yunjian_core PRIVATE ${sqlite_source})
target_include_directories(yunjian_core PRIVATE third_party/sqlite3mc)
set_target_properties(yunjian_core PROPERTIES C_VISIBILITY_PRESET hidden)

# 让 IDE（Qt Creator / VS / Xcode）按真实目录树展示源文件，
# 而不是默认的 "Header Files / Source Files" 两堆
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${CORE_SOURCES} ${CORE_HEADERS} ${NETWORK_SOURCES} ${NETWORK_HEADERS} ${sqlite_source})

# 链接 yunjian_core 的目标可包含业务状态、服务和网络头文件。
target_include_directories(yunjian_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../server/common
)

# 图片缩略图在 core/service 里用 QImage 生成，视频首帧由 QMediaPlayer 解码；
# 核心库因此需要 Gui 与 Multimedia，客户端本来就链接 Quick，不额外引入界面依赖
target_link_libraries(yunjian_core PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::Multimedia
)
if(APPLE)
    target_link_libraries(yunjian_core PRIVATE "-framework LocalAuthentication" "-framework Security")
elseif(WIN32)
    target_link_libraries(yunjian_core PRIVATE crypt32)
endif()
