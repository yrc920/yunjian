# ============================================================
#  ChatServer — TCP 长连接消息服务（boost::asio + gRPC）
#
#  一套代码、多实例部署：
#    config/<实例名>.ini  ->  build/bin/<实例名>/（可执行文件 + 依赖库 + config.ini）
#  新增实例只需往 config/ 下再放一份 ini，无需改动本文件。
#
#  依赖: yunjian_proto（共享 proto 库）+ gRPC/protobuf + Boost
#        + hiredis + jsoncpp（MySQL 走 yunjian_common 的 Boost.MySQL）
#  产物: 单配置为 bin/<实例名>/；多配置为 bin/<实例名>/<配置名>/
# ============================================================

set(SERVER_NAME ChatServer)

# ---------- 源文件清单 ----------
# ChatServer 同时承担两类角色：
#   1. 对客户端：TCP 长连接服务（CServer/CSession/LogicSystem）
#   2. 对服务间：gRPC 服务端（ChatServiceImpl）与客户端
#      （ChatGrpcClient 调对端聊天实例、StatusGrpcClient 调 StatusServer）
set(SERVER_SOURCES
    app/main.cpp         # 主入口：初始化配置、启动 TCP 与 gRPC
    rpc/ChatServiceImpl.cpp    # gRPC 服务实现（服务间消息转发）
    transport/CServer.cpp            # TCP 监听器（boost::asio acceptor）
    transport/CSession.cpp           # 单个 TCP 会话的收发
    logic/LogicSystem.cpp  # 业务分发：队列、分片、协议校验与注册
    logic/LogicSystemSession.cpp # 登录、登出、心跳
    logic/LogicSystemFriend.cpp  # 好友、申请、资料与备注
    logic/LogicSystemChat.cpp    # 单聊消息、已读、撤回、会话分页
    logic/LogicSystemGroup.cpp   # 群聊资料、成员与广播
    storage/ArchiveJanitor.cpp     # 过期消息归档（独立线程，分批搬运）
    protocol/MsgNode.cpp            # 消息协议编解码节点（包头+包体）
    storage/MysqlDao.cpp       # 连接池生命周期与用户资料读写
    storage/FriendDao.cpp      # 好友、申请、备注与好友列表
    storage/ChatDao.cpp        # 会话、消息、已读、撤回与归档
    storage/GroupDao.cpp       # 群资料、成员、权限与群系统消息
    storage/UserCache.cpp          # 用户资料的缓存读取（Redis + MySQL 回填）
    session/UserMgr.cpp            # 在线用户管理（uid -> session 映射）
    rpc/ChatGrpcClient.cpp     # 调用对端聊天实例的 gRPC 客户端
    rpc/StatusGrpcClient.cpp   # 调用 StatusServer：租约、位置、实例注册
    session/SessionRouter.cpp      # 在线位置缓存，未命中回源 StatusServer
)

# ---------- 头文件清单 ----------
# 列出头文件便于 IDE 展示，实际的 #include 依赖由编译器在构建时追踪
set(SERVER_HEADERS
    rpc/ChatServiceImpl.h
    transport/CServer.h
    transport/CSession.h
    logic/LogicSystem.h
    storage/ArchiveJanitor.h
    protocol/RequestValidation.h
    protocol/MsgNode.h
    storage/MysqlDao.h
    storage/UserCache.h
    session/UserMgr.h
    rpc/ChatGrpcClient.h
    rpc/StatusGrpcClient.h
    session/SessionRouter.h
    protocol/const.h
    protocol/data.h
)

# ---------- 实例清单 ----------
# 扫描 config/ 下的 ini，每个 ini 对应一个可独立启动的实例。
# CONFIGURE_DEPENDS 让 CMake 在新增/删除 ini 时自动重新配置。
file(GLOB CHAT_INSTANCE_CONFIGS CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/config/*.ini")
if(NOT CHAT_INSTANCE_CONFIGS)
    # 实例配置含本机地址与密钥，仓库只有 *.ini.example；
    # 首次构建据此生成实例配置；运行前仍需检查实例名称、端口和数据库等实际配置
    file(GLOB CHAT_INSTANCE_EXAMPLES "${CMAKE_CURRENT_SOURCE_DIR}/config/*.ini.example")
    if(NOT CHAT_INSTANCE_EXAMPLES)
        message(FATAL_ERROR
            "services/ChatServer/config/ 下既没有 *.ini 也没有 *.ini.example，"
            "至少需要从一份示例配置复制出实例配置")
    endif()
    foreach(example_path IN LISTS CHAT_INSTANCE_EXAMPLES)
        string(REPLACE ".example" "" instance_config "${example_path}")
        configure_file("${example_path}" "${instance_config}" COPYONLY)
        list(APPEND CHAT_INSTANCE_CONFIGS "${instance_config}")
    endforeach()
endif()
list(SORT CHAT_INSTANCE_CONFIGS)

# 列表按名字排序后取第一项作为主实例：
# 它的直接产物目录即 bin/<主实例名>/，其余实例目录再复制一份可执行文件
list(GET CHAT_INSTANCE_CONFIGS 0 CHAT_PRIMARY_CFG)
get_filename_component(CHAT_PRIMARY_NAME "${CHAT_PRIMARY_CFG}" NAME_WE)

# ---------- 可执行目标 ----------
add_executable(${SERVER_NAME} ${SERVER_SOURCES} ${SERVER_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${SERVER_SOURCES} ${SERVER_HEADERS})

target_include_directories(${SERVER_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

# ---------- 链接库 ----------
# yunjian_proto:            共享 proto 生成代码（静态库）
# gRPC::grpc++:          gRPC C++ 运行时
# protobuf::libprotobuf: protobuf 运行时
# Boost::filesystem:     路径处理
# Boost::headers:        仅头文件的 Boost 库（asio/beast 等）
# hiredis::hiredis:      Redis 客户端
# JsonCpp::JsonCpp:      JSON 库
# Threads::Threads:      线程支持
target_link_libraries(${SERVER_NAME} PRIVATE
    yunjian_common
    yunjian_proto
    gRPC::grpc++
    protobuf::libprotobuf
    Boost::filesystem
    Boost::headers
    hiredis::hiredis
    JsonCpp::JsonCpp
    Threads::Threads
)
if(WIN32)
    # Windows 下网络编程需要 ws2_32（Winsock）库
    target_link_libraries(${SERVER_NAME} PRIVATE ws2_32)
endif()

# 输出到主实例目录（其余实例目录在构建后整目录复制这份产物）
set_target_properties(${SERVER_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CHAT_PRIMARY_NAME}")

# ---------- 实例目录布局 ----------
# 可执行文件与 config.ini 必须落在同一目录，因此实例目录要与
# 可执行文件的实际落点严格对齐。两种生成器的落点规则不同：
#   · 单配置生成器（Ninja / Makefile，含本项目的 macOS/Linux 预设）：
#     CMAKE_BUILD_TYPE 决定配置，输出目录不再分层 -> bin/<实例名>/
#   · 多配置生成器（Visual Studio / Ninja Multi-Config，Windows 预设）：
#     CMake 会在输出目录下再追加一层配置名 -> bin/<实例名>/<配置名>/
# 用 CMAKE_CONFIGURATION_TYPES 区分两者，并让配置层用 $<CONFIG> 表达，
# 构建时才求值，同一份规则在三平台、Debug/Release 下都成立。
if(CMAKE_CONFIGURATION_TYPES)
    set(CHAT_INSTANCE_DIR_SUFFIX "/$<CONFIG>")
else()
    set(CHAT_INSTANCE_DIR_SUFFIX "")
endif()

# ---------- 多实例部署 ----------
# 服务按当前工作目录读取 config.ini，因此每个实例必须有独立目录：
#   build/bin/ChatServer/   <- config/ChatServer.ini
#   build/bin/ChatServer2/  <- config/ChatServer2.ini
# 启动方式与单实例完全相同：进入各自目录运行 ChatServer。
#
# 各平台依赖的落盘方式不同，但结论一致：
#   · Windows（vcpkg 动态三元组）：依赖 DLL 必须与可执行文件同目录。
#     vcpkg applocal 会在链接后递归解析，把直接依赖和间接依赖的 DLL
#     （如 Boost.Charconv 与 OpenSSL libssl/libcrypto）
#     一并拷入主实例目录。
#   · macOS / Linux：默认 triplet 的多数依赖静态链接，个别端口可用
#     动态库，构建产物通过 rpath 引用安装目录；复制实例目录不会自动
#     打包这些外部 .dylib/.so，跨机器部署时需另行处理。
# 非主实例复制主实例产物与已部署的 DLL，再覆盖自己的配置。
# 这保证同一构建环境下可启动，不等同于可跨机器搬迁的安装包。
foreach(cfg_path IN LISTS CHAT_INSTANCE_CONFIGS)
    get_filename_component(inst_name "${cfg_path}" NAME_WE)
    set(inst_dir "${CMAKE_BINARY_DIR}/bin/${inst_name}${CHAT_INSTANCE_DIR_SUFFIX}")

    # 非主实例：整目录复制主实例产物（可执行文件 + 已部署到目录中的依赖库）
    if(NOT inst_name STREQUAL CHAT_PRIMARY_NAME)
        add_custom_command(TARGET ${SERVER_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${inst_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_BINARY_DIR}/bin/${CHAT_PRIMARY_NAME}${CHAT_INSTANCE_DIR_SUFFIX}"
                "${inst_dir}"
            VERBATIM
            COMMENT "Deploy ChatServer -> bin/${inst_name}")
    endif()

    # 每个实例部署自己的 config.ini（统一命名为 config.ini）。
    # 对非主实例，本命令排在上面的整目录复制之后执行，从而覆盖掉
    # 主实例带过来的那份 config.ini，两条命令的顺序不能调换。
    add_custom_command(TARGET ${SERVER_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${cfg_path}" "${inst_dir}/config.ini"
        VERBATIM
        COMMENT "Deploy config.ini -> bin/${inst_name}")
endforeach()
