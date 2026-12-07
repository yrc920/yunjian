# 应用入口只组装运行环境。业务库源码、桌面依赖和 QML 注册分别在 cmake 目录的清单中维护。

#  YunJian Client — 聊天客户端（Qt6 桌面程序）
#
#  技术栈: Qt 6.8+ (Core / Gui / Network / Quick / QuickControls2 / QuickDialogs2) + C++17
#
#  目标划分:
#    yunjian_core  静态库：core/ 业务与数据 + network/ HTTP/TCP 传输
#                   包含加密 SQLite、图片与视频处理，不链接 QML 或窗口组件
#    yunjian       可执行：main.cpp + bridge/ + qml/ 界面层
#
#  界面用 QML 描述：qml/ 放页面与组件，bridge/ 是 QML 与 core 的唯一通道
#  （Q_PROPERTY / Q_INVOKABLE / QAbstractListModel）。
#
#  构建入口（两条路径共用本文件）:
#    1) Qt Creator：打开此文件，选择 Qt Kit，或从已配置环境的终端启动后导入预设
#    2) 命令行：cmake --preset <平台预设> && cmake --build --preset <平台预设>
#       macOS 和 Windows 均使用 Ninja，Debug/Release 由预设区分
#       QT_ROOT 指向 Qt SDK，Ninja 目录加入 PATH，Windows 另设置 QT_MINGW_ROOT
cmake_minimum_required(VERSION 3.27)

# 环境与工具链
# macOS 由 CMake 调用当前 Xcode 工具链。Windows 官方 Qt MinGW 包需要配套的 MinGW-w64。
# Kit、显式工具链和已指定的编译器优先。命令行可在 project() 探测之前用 QT_MINGW_ROOT 指定套件。
if(CMAKE_HOST_WIN32 AND NOT CMAKE_TOOLCHAIN_FILE)
    if(NOT CMAKE_CXX_COMPILER AND "$ENV{CXX}" STREQUAL "")
        if("$ENV{QT_MINGW_ROOT}" STREQUAL "")
            message(FATAL_ERROR
                "请在 Qt Creator 中选择 Qt MinGW Kit，或将 QT_MINGW_ROOT 设置为配套的 MinGW-w64 安装目录。\n"
                "环境变量的设置示例见 docs/02-build.md。")
        endif()

        set(mingw_bin "$ENV{QT_MINGW_ROOT}/bin")
        if(NOT EXISTS "${mingw_bin}/g++.exe")
            message(FATAL_ERROR "QT_MINGW_ROOT 指向的目录缺少 bin/g++.exe。请检查 MinGW-w64 安装路径。")
        endif()
        set(CMAKE_CXX_COMPILER "${mingw_bin}/g++.exe")
        if(NOT CMAKE_C_COMPILER AND "$ENV{CC}" STREQUAL "")
            set(CMAKE_C_COMPILER "${mingw_bin}/gcc.exe")
        endif()
    endif()

    # EXE 图标优先用同一套 MinGW 的 windres 嵌入。手动指定的 RC 交给 CMake 处理。
    if(IS_ABSOLUTE "${CMAKE_CXX_COMPILER}" AND NOT CMAKE_RC_COMPILER AND "$ENV{RC}" STREQUAL "")
        get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        if(EXISTS "${compiler_dir}/windres.exe")
            set(CMAKE_RC_COMPILER "${compiler_dir}/windres.exe")
        endif()
    endif()
endif()

# macOS 部署目标在 project() 之前设置。已有配置和环境变量优先。
if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET
        AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment version")
endif()
project(yunjian VERSION 1.2.0 LANGUAGES C CXX)

# 项目语言与标准
# C 用于编译 SQLite，macOS 的窗口和钥匙串适配使用 Objective-C++。
if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Qt 自动生成
# 核心库和应用都包含 Q_OBJECT 类。CMake 生成元对象代码，并将 .qrc 资源编入对应目标。
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
# 构建目录也参与头文件查找，供生成的 Qt 代码使用。
set(CMAKE_INCLUDE_CURRENT_DIR ON)

# 公共编译选项
# 固定输入与执行字符集，避免编译器按系统代码页解释中文源码。
if(MSVC)
    add_compile_options(/utf-8)
else()
    add_compile_options(-finput-charset=UTF-8 -fexec-charset=UTF-8)
endif()

# 查找 Qt
# Kit 设置的 Qt6_DIR 或 CMAKE_PREFIX_PATH 优先，预设不覆盖它们。
# 命令行构建把 QT_ROOT 指向 Qt SDK，这里在 project() 之后补进查找路径。
if(NOT "$ENV{QT_ROOT}" STREQUAL "" AND NOT "$ENV{QT_ROOT}" IN_LIST CMAKE_PREFIX_PATH)
    list(APPEND CMAKE_PREFIX_PATH "$ENV{QT_ROOT}")
endif()
find_package(Qt6 6.8 REQUIRED COMPONENTS
    Core Gui Widgets Network Qml Quick QuickControls2 QuickDialogs2 Multimedia)
qt_policy(SET QTP0004 NEW)

# 部分 Qt 安装包会传递 AGL。先检查当前 macOS SDK，再按需去掉无法链接的 AGL 项。
if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
    get_target_property(qt_gl_frameworks WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    set(agl_link_item "(^-framework[ ]+AGL$|/AGL\\.framework(/.*)?$)")
    set(agl_frameworks ${qt_gl_frameworks})
    list(FILTER agl_frameworks INCLUDE REGEX "${agl_link_item}")
    if(agl_frameworks)
        include(CheckLinkerFlag)
        check_linker_flag(CXX "LINKER:-framework,AGL" YUNJIAN_SDK_HAS_AGL)
        if(NOT YUNJIAN_SDK_HAS_AGL)
            list(FILTER qt_gl_frameworks EXCLUDE REGEX "${agl_link_item}")
            set_property(TARGET WrapOpenGL::WrapOpenGL PROPERTY
                INTERFACE_LINK_LIBRARIES "${qt_gl_frameworks}")
        endif()
    endif()
endif()

# 客户端目标
# 先定义核心库，再注册桌面应用、QML 和平台部署规则。
include(cmake/Core.cmake)
include(cmake/Desktop.cmake)

# 测试
# 默认注册缓存和界面测试。只构建应用时可在配置时关闭 BUILD_TESTING。
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
