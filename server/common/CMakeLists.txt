# 公共库提供配置、存储连接、日志与传输，业务处理器保留在各服务目标里。

add_library(yunjian_common STATIC
    cache/CacheKeys.h
    cache/RedisMgr.cpp
    cache/RedisMgr.h
    config/ConfigMgr.cpp
    config/ConfigMgr.h
    database/MessageRevision.h
    database/MysqlGuard.cpp
    database/MysqlGuard.h
    database/MysqlPool.cpp
    database/MysqlPool.h
    database/MysqlSession.cpp
    database/MysqlSession.h
    logging/Log.cpp
    logging/Log.h
    network/IOContextPool.cpp
    network/IOContextPool.h
    network/TlsContext.cpp
    network/TlsContext.h
    network/TlsSocket.cpp
    network/TlsSocket.h
    protocol/JsonUtil.h
    protocol/Protocol.h
    util/Defer.h
    util/Singleton.h
)
get_target_property(common_sources yunjian_common SOURCES)
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${common_sources})

target_include_directories(yunjian_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# TLS 和 Boost.MySQL 类型在公共头文件中使用。
find_package(OpenSSL REQUIRED)
find_package(boost_mysql CONFIG REQUIRED)
target_link_libraries(yunjian_common PUBLIC
    Boost::filesystem
    Boost::headers
    hiredis::hiredis
    spdlog::spdlog
    OpenSSL::SSL
    OpenSSL::Crypto
    Boost::mysql
    Threads::Threads
)
