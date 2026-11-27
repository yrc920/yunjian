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
    bridge/chat/chatbridgecontacts.cpp
    bridge/chat/chatbridgeconversation.cpp
    bridge/chat/chatbridgegroup.cpp
    bridge/chat/chatbridgemessages.cpp
    bridge/chat/chatbridgeresources.cpp
    bridge/platform/imagecropper.cpp
    bridge/platform/traycontroller.cpp
    bridge/platform/windowchrome.cpp
)
if(APPLE)
    list(APPEND BRIDGE_SOURCES bridge/platform/windowchrome_mac.mm)
endif()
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

# ------------------------------------------------------------
#  可执行目标
#  WIN32 标志：仅 Windows 生效——生成 GUI 子系统程序（无控制台黑窗），
#  入口仍为 main()；macOS/Linux 下该标志被忽略，Qt 自动处理 GUI 程序
# ------------------------------------------------------------
add_executable(yunjian WIN32
    app/main.cpp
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
    FILES app/main.cpp ${BRIDGE_SOURCES} ${BRIDGE_HEADERS} resources/rc.qrc)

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

# ------------------------------------------------------------
#  构建后部署（三平台统一）：把运行必需的 config.ini 拷到产物同目录
#  （Windows/Linux 为 bin/，macOS 为 .app/Contents/MacOS/），
#  保证程序可直接运行
# ------------------------------------------------------------
# config.ini 含服务器地址与密钥，仓库只有 config.ini.example，缺失时用它代替
set(YUNJIAN_CLIENT_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/config.ini")
if(NOT EXISTS "${YUNJIAN_CLIENT_CONFIG}")
    set(YUNJIAN_CLIENT_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/config.ini.example")
endif()

add_custom_command(TARGET yunjian POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${YUNJIAN_CLIENT_CONFIG}"
        "$<TARGET_FILE_DIR:yunjian>/config.ini"
    COMMENT "Copy config.ini to output"
)

# ------------------------------------------------------------
#  Qt 运行库部署（仅 Windows 需要）：macOS/Linux 的 Qt 库位于系统
#  标准路径，构建产物直接可运行；Windows 的 Qt 为绿色安装，
#  DLL 不在系统路径，需通过 windeployqt 把 Qt6*.dll、平台插件
#  （platforms/qwindows.dll）与 MinGW 运行时（libgcc/libstdc++/
#  libwinpthread）拷到产物同目录，保证双击即可运行，无需配置
#  Qt 的 PATH
# ------------------------------------------------------------
if(WIN32)
    find_program(WINDEPLOYQT_EXECUTABLE windeployqt
        HINTS "$ENV{QT_ROOT}/bin" "${CMAKE_PREFIX_PATH}/bin")
    if(WINDEPLOYQT_EXECUTABLE)
        add_custom_command(TARGET yunjian POST_BUILD
            COMMAND "${WINDEPLOYQT_EXECUTABLE}"
                    --compiler-runtime --no-translations
                    --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml"
                    "$<TARGET_FILE:yunjian>"
            COMMENT "Deploy Qt runtime libraries via windeployqt")
    endif()
endif()
