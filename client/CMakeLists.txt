# ============================================================
#  YunJian Client — 聊天客户端（Qt6 桌面程序）
#
#  技术栈: Qt 6.5 (Core / Gui / Network / Quick / QuickControls2 / QuickDialogs2) + C++17
#
#  目标划分（库边界由链接器强制，不靠自觉）:
#    yunjian_core  静态库：core/ 业务与数据 + network/ HTTP/TCP 传输
#                   包含 SQLite、图片与视频处理，不链接 QML 或窗口组件
#    yunjian       可执行：app/main.cpp + bridge/ + qml/ 界面层
#
#  界面用 QML 描述：qml/ 放页面与组件，bridge/ 是 QML 与 core 的唯一通道
#  （Q_PROPERTY / Q_INVOKABLE / QAbstractListModel）。
#
#  构建入口（两条路径共用本文件）:
#    1) Qt Creator：选择 Qt 6.5 Kit 打开工程，Kit 自动注入编译器与 Qt 路径
#    2) 命令行：cmake --preset <平台预设> && cmake --build --preset <平台预设>
#       三平台均为单配置生成器（Ninja），Debug/Release 由预设区分
# ============================================================
cmake_minimum_required(VERSION 3.16)

# 编译器（跨平台统一由 Kit 或系统提供）：macOS/Linux 使用系统 clang/gcc，
# 无需任何设置；Windows 使用 Qt 安装包自带的 MinGW 11.2（mingw1120_64），
# 两种来源任选其一，互不覆盖：
#  1) Qt Creator：选择 Qt 6.5 MinGW Kit 打开工程，Kit 直接指定编译器
#  2) 命令行/VSCode：QT_MINGW_ROOT 环境变量（在 project() 之前设置）
# 注意：Windows 端不使用 MSVC——Qt 官方安装包的 Windows 桌面套件是
# MinGW 构建，与 MSVC 编译出的库 ABI 不兼容，两者不能混用。
if(WIN32 AND NOT CMAKE_CXX_COMPILER)
    if(NOT DEFINED ENV{QT_MINGW_ROOT})
        message(FATAL_ERROR
            "未指定 Windows 编译器，两种方式任选其一：\n"
            "  1) Qt Creator：选择 Qt 6.5 MinGW Kit 打开工程\n"
            "  2) 命令行/VSCode：setx QT_MINGW_ROOT \"D:\\Qt\\Tools\\mingw1120_64\"\n"
            "     （必须是与 Qt 6.5 配套的 MinGW 11.2，即 Qt 自带 mingw1120_64，\n"
            "      其他版本 ABI 不兼容），设置后重新打开 VSCode 再 configure。")
    endif()
    set(CMAKE_C_COMPILER "$ENV{QT_MINGW_ROOT}/bin/gcc.exe")
    set(CMAKE_CXX_COMPILER "$ENV{QT_MINGW_ROOT}/bin/g++.exe")
endif()

# Windows 的 EXE 图标由同一套 MinGW 工具链的 windres 嵌入。
if(WIN32 AND NOT CMAKE_RC_COMPILER AND NOT DEFINED ENV{RC})
    get_filename_component(YUNJIAN_MINGW_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(CMAKE_RC_COMPILER NAMES windres.exe windres
        HINTS "${YUNJIAN_MINGW_BIN}" "$ENV{QT_MINGW_ROOT}/bin")
endif()

project(yunjian VERSION 1.2.0 LANGUAGES CXX)

# macOS 的窗口装饰要调用 AppKit，单独开 Objective-C++；Windows 侧只有空实现
if(APPLE)
    enable_language(OBJCXX)
endif()

# ---------- C++ 标准 ----------
# 项目统一使用 C++17，编译期强制（不满足则报错）
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------- Qt 自动工具 ----------
# moc（元对象编译）与 rcc（资源编译）由 CMake 自动处理：
# 源码中出现的 Q_OBJECT 类、.qrc 文件都不用手写额外步骤。
# 静态库与可执行目标共用这些开关，yunjian_core 中的 Q_OBJECT 类同样会被 moc。
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
# 让编译器默认在当前目录找头文件（配合下方 include 目录使用）
set(CMAKE_INCLUDE_CURRENT_DIR ON)

# ---------- 源码编码 ----------
# 源码统一 UTF-8（无 BOM）；显式固定输入与执行字符集，
# 避免 MinGW 在中文 Windows 上按系统代码页解析中文注释与字符串
if(MSVC)
    add_compile_options(/utf-8)
else()
    add_compile_options(-finput-charset=UTF-8 -fexec-charset=UTF-8)
endif()

# ---------- 查找 Qt（Windows/macOS/Linux 通用）----------
# Qt 安装路径两种来源（任选其一，互不覆盖）：
#  1) Qt Creator：选择本机 Qt 6.5 Kit（三平台通用），Kit 自动注入 CMAKE_PREFIX_PATH
#  2) 命令行/VSCode：QT_ROOT 环境变量
find_package(Qt6 6.5 QUIET COMPONENTS Core Gui Widgets Network Sql Quick QuickControls2 QuickDialogs2 Multimedia)
if(NOT Qt6_FOUND AND DEFINED ENV{QT_ROOT})
    list(APPEND CMAKE_PREFIX_PATH "$ENV{QT_ROOT}")
    find_package(Qt6 6.5 QUIET COMPONENTS Core Gui Widgets Network Sql Quick QuickControls2 QuickDialogs2 Multimedia)
endif()
if(NOT Qt6_FOUND)
    message(FATAL_ERROR
        "找不到 Qt 6.5（Core/Gui/Widgets/Network/Quick/QuickControls2/QuickDialogs2），两种方式任选其一：\n"
        "  1) Qt Creator：选择本机 Qt 6.5 Kit 打开工程\n"
        "  2) 命令行/VSCode：设置 QT_ROOT 环境变量\n"
        "       macOS/Linux: export QT_ROOT=~/Qt/6.5.3/macos\n"
        "       Windows:      setx QT_ROOT D:\\Qt\\6.5.3\\mingw_64")
endif()

include(cmake/Core.cmake)
include(cmake/Desktop.cmake)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
