# QWindowKit

这里固定使用 QWindowKit 提交 `28d474f225fda46e5455e9bc1a4090db3cac0b8a`，保留了编译所需的源文件、CMake 文件和许可证。此版本不需要单独引入 `qmsetup`，配置和编译均可离线进行。[上游提交](https://github.com/stdware/qwindowkit/commit/28d474f225fda46e5455e9bc1a4090db3cac0b8a)

上游归档的 SHA-256 为 `86ae7af093ae1217901b402b40b93a36acb36f4b304fef3aaa049cc22e6206fd`。源码按 Apache-2.0 发布。[许可证](LICENSE)

云笺的 Cocoa 窗口使用 `system-button-gap` 调整自定义区域里三个原生窗口按钮的间距。位置更新沿用 QWindowKit 的原生按钮布局，全屏时由 AppKit 布局。[Cocoa 实现](src/core/contexts/cocoawindowcontext.mm)
