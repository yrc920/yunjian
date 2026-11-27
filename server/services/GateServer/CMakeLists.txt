# ============================================================
#  GateServer — HTTP 网关（boost::beast）
#  对外暴露 HTTP 接口，转发 gRPC 请求到后端服务
#
#  依赖: yunjian_proto（共享 proto 库）+ gRPC/protobuf + Boost
#        + hiredis + jsoncpp + Boost.MySQL
#  产物: 单配置为 bin/GateServer/，多配置为 bin/GateServer/<配置名>/
#        macOS/Linux 预设使用单配置 Ninja，Windows 预设使用多配置 Visual Studio
# ============================================================

# 可执行文件名（同时用于输出目录与部署）
set(SERVER_NAME GateServer)

# ---------- 源文件清单 ----------
# 每个服务自持源码：GateServer 同时消费 Status 与 Verify
# 两个 gRPC 服务，因此链接对应的客户端封装
set(SERVER_SOURCES
    app/main.cpp        # 主入口：初始化配置、Redis、MySQL、服务
    http/CServer.cpp           # HTTP 服务骨架（boost::beast 监听）
    http/HttpConnection.cpp    # 单个 HTTP 连接的处理（明文与 HTTPS 共用）
    http/LogicSystem.cpp       # 业务分发：URL 路由 -> 具体处理函数
    auth/MysqlDao.cpp          # 数据访问层（用户表查询等）
    rpc/StatusGrpcClient.cpp  # 调用 StatusServer 的 gRPC 客户端
    rpc/VerifyGrpcClient.cpp  # 调用 VerifyServer 的 gRPC 客户端
    auth/PasswordHash.cpp      # 密码哈希与校验（libsodium Argon2id）
    auth/PasswordPool.cpp      # 口令哈希线程池（不占用 HTTP IO 线程）
)

# ---------- 头文件清单 ----------
# 列出头文件便于 IDE 展示，实际的 #include 依赖由编译器在构建时追踪
# 因此被包含的头文件发生改动时，相关源文件会重新编译
set(SERVER_HEADERS
    http/CServer.h
    http/HttpConnection.h
    http/LogicSystem.h
    auth/MysqlDao.h
    rpc/StatusGrpcClient.h
    rpc/VerifyGrpcClient.h
    auth/PasswordHash.h
    auth/PasswordPool.h
    http/const.h
)

# ---------- 可执行目标 ----------
add_executable(${SERVER_NAME} ${SERVER_SOURCES} ${SERVER_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${SERVER_SOURCES} ${SERVER_HEADERS})

# 源码内 #include "xxx.h" 可直接引用本服务头文件
target_include_directories(${SERVER_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

# ---------- 链接库 ----------
# yunjian_proto:            共享 proto 生成代码（静态库）
# gRPC::grpc++:          gRPC C++ 运行时
# protobuf::libprotobuf: protobuf 运行时
# Boost::filesystem:     路径处理
# Boost::headers:        仅头文件的 Boost 库（asio/beast 等）
# hiredis::hiredis:      Redis 客户端
# JsonCpp::JsonCpp:      JSON 库
# unofficial-sodium::sodium: 口令哈希（Argon2id）
# OpenSSL 由 yunjian_common 以 PUBLIC 传递（TlsSocket/TlsContext 在那里）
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
    unofficial-sodium::sodium
    Threads::Threads
)
if(WIN32)
    # Windows 下网络编程需要 ws2_32（Winsock）库
    target_link_libraries(${SERVER_NAME} PRIVATE ws2_32)
endif()

# 输出到统一的 bin/<服务名>/ 目录（Debug/Release 由配置决定）
set_target_properties(${SERVER_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${SERVER_NAME}")

# 构建后部署：三平台均复制 config.ini，Windows 额外复制可识别的运行时 DLL
# TARGET_FILE_DIR 自动对应单配置目录或多配置的 Debug/Release 子目录
yunjian_deploy(${SERVER_NAME})
