# 应用入口只组装运行环境。业务库源码、桌面依赖和 QML 注册分别在 cmake 目录的清单中维护。

#  YunJian Client — 聊天客户端（Qt6 桌面程序）
#
#  技术栈: Qt 6.8 (Core / Gui / Network / Quick / QuickControls2 / QuickDialogs2) + C++17
#
#  目标划分（库边界由链接器强制，不靠自觉）:
#    yunjian_core  静态库：core/ 业务与数据 + network/ HTTP/TCP 传输
#                   包含 SQLite、图片与视频处理，不链接 QML 或窗口组件
#    yunjian       可执行：main.cpp + bridge/ + qml/ 界面层
#
#  界面用 QML 描述：qml/ 放页面与组件，bridge/ 是 QML 与 core 的唯一通道
#  （Q_PROPERTY / Q_INVOKABLE / QAbstractListModel）。
#
#  构建入口（两条路径共用本文件）:
#    1) Qt Creator：选择 Qt 6.8 Kit 打开工程，Kit 自动注入编译器与 Qt 路径
#    2) 命令行：cmake --preset <平台预设> && cmake --build --preset <平台预设>
#       三平台均为单配置生成器（Ninja），Debug/Release 由预设区分
cmake_minimum_required(VERSION 3.27)

# 编译器（跨平台统一由 Kit 或系统提供）：macOS/Linux 使用系统 clang/gcc，
# 无需任何设置；Windows 使用 Qt 6.8 配套的 MinGW-w64 13.1（mingw1310_64），
# 两种来源任选其一，互不覆盖：
#  1) Qt Creator：选择 Qt 6.8 MinGW Kit 打开工程，Kit 直接指定编译器
#  2) 命令行/VSCode：QT_MINGW_ROOT 环境变量（在 project() 之前设置）
# 注意：Windows 端不使用 MSVC——Qt 官方安装包的 Windows 桌面套件是
# MinGW 构建，与 MSVC 编译出的库 ABI 不兼容，两者不能混用。
if(CMAKE_HOST_WIN32 AND NOT CMAKE_CXX_COMPILER AND NOT CMAKE_TOOLCHAIN_FILE)
    if(NOT DEFINED ENV{QT_MINGW_ROOT})
        message(FATAL_ERROR
            "未指定 Windows 编译器，两种方式任选其一：\n"
            "  1) Qt Creator：选择 Qt 6.8 MinGW Kit 打开工程\n"
            "  2) 命令行/VSCode：setx QT_MINGW_ROOT \"D:\\Qt\\Tools\\mingw1310_64\"\n"
            "     请使用与 Qt 6.8 配套的 MinGW-w64 13.1，设置后重新打开终端。")
    endif()
    set(CMAKE_C_COMPILER "$ENV{QT_MINGW_ROOT}/bin/gcc.exe")
    set(CMAKE_CXX_COMPILER "$ENV{QT_MINGW_ROOT}/bin/g++.exe")
endif()

# Windows 的 EXE 图标由同一套 MinGW 工具链的 windres 嵌入。
if(CMAKE_HOST_WIN32 AND NOT CMAKE_RC_COMPILER AND NOT DEFINED ENV{RC})
    get_filename_component(YUNJIAN_MINGW_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(CMAKE_RC_COMPILER NAMES windres.exe windres
        HINTS "${YUNJIAN_MINGW_BIN}" "$ENV{QT_MINGW_ROOT}/bin")
endif()

# 用 Qt 6.8 的最低系统版本作为默认部署目标，避免新 Xcode 把发布包限制在构建机版本。
if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment version" FORCE)
endif()
project(yunjian VERSION 1.2.0 LANGUAGES C CXX)

# QWindowKit 的 Cocoa 实现使用 Objective-C++。
if(APPLE)
    enable_language(OBJCXX)
endif()

# C++ 标准
# 项目统一使用 C++17，编译期强制（不满足则报错）
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Qt 自动工具
# moc（元对象编译）与 rcc（资源编译）由 CMake 自动处理：
# 源码中出现的 Q_OBJECT 类、.qrc 文件都不用手写额外步骤。
# 静态库与可执行目标共用这些开关，yunjian_core 中的 Q_OBJECT 类同样会被 moc。
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
# 让编译器默认在当前目录找头文件（配合下方 include 目录使用）
set(CMAKE_INCLUDE_CURRENT_DIR ON)

# 源码编码
# 源码统一 UTF-8（无 BOM）；显式固定输入与执行字符集，
# 避免 MinGW 在中文 Windows 上按系统代码页解析中文注释与字符串
if(MSVC)
    add_compile_options(/utf-8)
else()
    add_compile_options(-finput-charset=UTF-8 -fexec-charset=UTF-8)
endif()

# ---------- 查找 Qt（Windows/macOS/Linux 通用）----------
# Qt Creator 由 Kit 指定 Qt；命令行可指定 Qt6_DIR 或在查找之前提供 QT_ROOT。
if(DEFINED ENV{QT_ROOT})
    list(PREPEND CMAKE_PREFIX_PATH "$ENV{QT_ROOT}")
endif()
find_package(Qt6 6.8 REQUIRED COMPONENTS
    Core Gui Widgets Network Qml Quick QuickControls2 QuickDialogs2 Multimedia)
qt_policy(SET QTP0004 NEW)

# Qt 6.8.3 的旧预编译包会传递 AGL。只有当前 SDK 确实无法链接 AGL 时才去掉该项。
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

include(cmake/Core.cmake)
include(cmake/Desktop.cmake)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
