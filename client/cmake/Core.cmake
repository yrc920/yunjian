set(CORE_SOURCES
    core/global.cpp
    core/log.cpp
    core/state/userdata.cpp
    core/state/usermgr.cpp
    core/state/usermgrcontacts.cpp
    core/state/usermgrconversation.cpp
    core/state/usermgrgroup.cpp
    core/state/usermgrresources.cpp
    core/store/localstore.cpp
    core/store/localstorecontacts.cpp
    core/store/localstoremessages.cpp
    core/service/authservice.cpp
    core/service/autologinstore.cpp
    core/service/sessionservice.cpp
    core/service/chat/chatservice.cpp
    core/service/chat/chatservicehistory.cpp
    core/service/chat/chatservicesend.cpp
    core/service/chat/chatservicetransfers.cpp
    core/service/groupservice.cpp
    core/service/friendservice.cpp
    core/service/profileservice.cpp
    core/service/fileservice.cpp
    core/timeformat.cpp
    core/videothumbnail.cpp
)

set(CORE_HEADERS
    core/global.h
    core/log.h
    core/singleton.h
    core/state/userdata.h
    core/state/usermgr.h
    core/store/localstore.h
    core/service/autologinstore.h
    core/service/authservice.h
    core/service/sessionservice.h
    core/service/chat/chatservice.h
    core/service/groupservice.h
    core/service/friendservice.h
    core/service/profileservice.h
    core/service/fileservice.h
    core/timeformat.h
    core/videothumbnail.h
)

set(NETWORK_SOURCES
    network/httpmgr.cpp
    network/tcpmgr.cpp
    network/tcpthread.cpp
    network/filetcpmgr.cpp
    network/filetcpthread.cpp
)
set(NETWORK_HEADERS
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

# 让 IDE（Qt Creator / VS / Xcode）按真实目录树展示源文件，
# 而不是默认的 "Header Files / Source Files" 两堆
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${CORE_SOURCES} ${CORE_HEADERS} ${NETWORK_SOURCES} ${NETWORK_HEADERS})

# 链接 yunjian_core 的目标可包含业务状态、服务和网络头文件。
target_include_directories(yunjian_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/core/state
    ${CMAKE_CURRENT_SOURCE_DIR}/core/store
    ${CMAKE_CURRENT_SOURCE_DIR}/core/service
    ${CMAKE_CURRENT_SOURCE_DIR}/core/service/chat
    ${CMAKE_CURRENT_SOURCE_DIR}/network
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../server/common
)

# 图片缩略图在 core/service 里用 QImage 生成，视频首帧由 QMediaPlayer 解码；
# 核心库因此需要 Gui 与 Multimedia，客户端本来就链接 Quick，不额外引入界面依赖
target_link_libraries(yunjian_core PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::Sql
    Qt6::Multimedia
)
