# 客户端可执行目标负责连接界面与业务库，并收齐各平台启动需要的资源。

set(BRIDGE_SOURCES
    bridge/app/shellbridge.cpp
    bridge/auth/loginbridge.cpp
    bridge/auth/registerbridge.cpp
    bridge/auth/resetbridge.cpp
    bridge/models/friendlistmodel.cpp
    bridge/models/grouplistmodel.cpp
    bridge/models/conversationmodel.cpp
    bridge/models/conversationfiltermodel.cpp
    bridge/models/applylistmodel.cpp
    bridge/models/messagemodel.cpp
    bridge/chat/composerbridge.cpp
    bridge/chat/messagetext.cpp
    bridge/chat/chatbridge.cpp
    bridge/chat/contactactions.cpp
    bridge/chat/conversationactions.cpp
    bridge/chat/groupactions.cpp
    bridge/chat/messageactions.cpp
    bridge/chat/fileactions.cpp
    bridge/platform/imagecropper.cpp
    bridge/platform/traycontroller.cpp
    bridge/platform/windowchrome.cpp
)
set(BRIDGE_HEADERS
    bridge/app/shellbridge.h
    bridge/app/pagebridge.h
    bridge/platform/windowchrome.h
    bridge/auth/loginbridge.h
    bridge/auth/registerbridge.h
    bridge/auth/resetbridge.h
    bridge/models/friendlistmodel.h
    bridge/models/grouplistmodel.h
    bridge/models/conversationmodel.h
    bridge/models/conversationfiltermodel.h
    bridge/models/applylistmodel.h
    bridge/models/messagemodel.h
    bridge/chat/composerbridge.h
    bridge/chat/messagetext.h
    bridge/chat/chatbridge.h
    bridge/platform/imagecropper.h
    bridge/platform/traycontroller.h
)

#  可执行目标
#  WIN32 标志：仅 Windows 生效——生成 GUI 子系统程序（无控制台黑窗），
#  入口仍为 main()；macOS/Linux 下该标志被忽略，Qt 自动处理 GUI 程序
add_executable(yunjian WIN32
    main.cpp
    ${BRIDGE_SOURCES} ${BRIDGE_HEADERS}
    resources/rc.qrc
)

target_include_directories(yunjian PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/bridge/app
    ${CMAKE_CURRENT_SOURCE_DIR}/bridge/auth
    ${CMAKE_CURRENT_SOURCE_DIR}/bridge/chat
    ${CMAKE_CURRENT_SOURCE_DIR}/bridge/models
    ${CMAKE_CURRENT_SOURCE_DIR}/bridge/platform
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES main.cpp ${BRIDGE_SOURCES} ${BRIDGE_HEADERS} resources/rc.qrc)

include(cmake/Qml.cmake)

# 链接关系即分层关系：可执行依赖业务库与 Quick，业务库不认识它们
target_link_libraries(yunjian PRIVATE
    yunjian_core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::QuickDialogs2
)

if(APPLE OR WIN32)
    # 只编译 Quick 窗口模块。随应用静态链接，不需要额外部署窗口插件。
    set(QT_VERSION_MAJOR 6)
    set(QT_VERSION "${Qt6_VERSION}")
    set(QWINDOWKIT_BUILD_STATIC ON)
    set(QWINDOWKIT_BUILD_WIDGETS OFF)
    set(QWINDOWKIT_BUILD_QUICK ON)
    set(QWINDOWKIT_BUILD_EXAMPLES OFF)
    set(QWINDOWKIT_BUILD_TESTS OFF)
    set(QWINDOWKIT_BUILD_DOCUMENTATIONS OFF)
    set(QWINDOWKIT_ENABLE_STYLE_AGENT OFF)
    set(QWINDOWKIT_INSTALL OFF)
    add_subdirectory(third_party/qwindowkit EXCLUDE_FROM_ALL)
    target_compile_definitions(yunjian PRIVATE YUNJIAN_WINDOWKIT)
    target_link_libraries(yunjian PRIVATE QWindowKit::Quick)
endif()

# 输出目录：构建目录下的 bin/（三平台产物统一在 build/<preset>/bin/ 下）
set_target_properties(yunjian PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# SVG 是图标源文件；PNG 用于页面与窗口，ICO/ICNS 用于系统应用图标。
# Windows 需将图标嵌入 EXE，macOS 需随 bundle 放入 Resources。
if(WIN32)
    target_sources(yunjian PRIVATE resources/yunjian.rc)
    target_include_directories(yunjian PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/resources")
endif()
if(APPLE)
    target_sources(yunjian PRIVATE bridge/platform/windowchrome_mac.mm)
    target_link_libraries(yunjian PRIVATE "-framework QuartzCore")

    # macOS 原生文件对话框以 bundle identifier 作为偏好域，必须使用稳定的非空标识。
    # Windows/Linux 由各自的平台文件选择器处理，不使用 macOS bundle 元数据。
    set_target_properties(yunjian PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "云笺"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.yunjian.client"
        MACOSX_BUNDLE_ICON_FILE "yunjian.icns"
        # 版本号与 project(VERSION) 同源：Finder「显示简介」和崩溃报告都要读它
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    )
    target_sources(yunjian PRIVATE resources/yunjian.icns)
    set_source_files_properties(resources/yunjian.icns PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources"
    )
endif()

# 开发可用示例配置。正式打包前在源码目录保存实际网关地址和 TLS 开关。
set(YUNJIAN_CLIENT_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/config.ini")
if(NOT EXISTS "${YUNJIAN_CLIENT_CONFIG}")
    set(YUNJIAN_CLIENT_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/config.ini.example")
endif()

if(APPLE)
    # 配置作为 bundle 资源随包签名，Contents/MacOS 只放可执行文件。
    set(BUNDLE_CONFIG "${CMAKE_CURRENT_BINARY_DIR}/config.ini")
    configure_file("${YUNJIAN_CLIENT_CONFIG}" "${BUNDLE_CONFIG}" COPYONLY)
    set_source_files_properties("${BUNDLE_CONFIG}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(yunjian PRIVATE "${BUNDLE_CONFIG}")
else()
    add_custom_command(TARGET yunjian POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${YUNJIAN_CLIENT_CONFIG}" "$<TARGET_FILE_DIR:yunjian>/config.ini"
        COMMENT "Copy config.ini to output"
    )
endif()

# Windows 构建后用 windeployqt 收齐 DLL、QML 插件和 MinGW 运行库。
# macOS 发布时另用 macdeployqt 部署 Qt，再对应用包签名。
if(WIN32)
    # 使用当前 Qt 包导入的工具，避免 PATH 选中另一个 Kit 的 windeployqt。
    if(TARGET Qt6::windeployqt)
        add_custom_command(TARGET yunjian POST_BUILD
            COMMAND "$<TARGET_FILE:Qt6::windeployqt>"
                    --compiler-runtime --no-translations
                    --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml"
                    "$<TARGET_FILE:yunjian>"
            COMMENT "Deploy Qt runtime libraries via windeployqt")
    endif()
endif()
