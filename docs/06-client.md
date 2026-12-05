# 06 · 客户端开发

桌面端由 Qt Quick 页面和 C++ 业务库组成。[应用入口](../client/main.cpp) 初始化配置、日志和 QML 引擎。`yunjian_core` 编译业务和网络代码，桌面可执行目标 `yunjian` 再加入 QML、交互桥接和桌面能力。

| 要改的内容 | 先看哪里 |
| --- | --- |
| 登录、注册和密码重置 | [`qml/auth/`](../client/qml/auth/)、[`bridge/auth/`](../client/bridge/auth/)、[`authservice.cpp`](../client/core/service/authservice.cpp) |
| 窗口外框、导航与窄窗搜索 | [`qml/app/`](../client/qml/app/) 与 [`windowchrome.cpp`](../client/bridge/platform/windowchrome.cpp) |
| 会话列表、输入区、消息时间线 | [`qml/chat/`](../client/qml/chat/)、[`bridge/chat/`](../client/bridge/chat/) 与 [`bridge/models/`](../client/bridge/models/) |
| 联系人、新朋友、群资料 | [`qml/contacts/`](../client/qml/contacts/)、[`friendservice.cpp`](../client/core/service/friendservice.cpp) 和 [`groupservice.cpp`](../client/core/service/groupservice.cpp) |
| 主题、间距和通用交互 | [`Theme.qml`](../client/qml/theme/Theme.qml) 与 [`qml/components/`](../client/qml/components/) |
| 连接、状态和本地数据 | [`network/`](../client/network/)、[`core/state/`](../client/core/state/) 与 [`core/store/`](../client/core/store/) |

## 页面如何拿到数据

以发送消息为例，输入区把动作交给桥接层，聊天服务管理待确认状态，网络层编码并发送请求。回执和推送交给业务服务更新状态，通过列表模型传给 QML。对应的发送、历史和文件处理入口分别在 [`chatsend.cpp`](../client/core/service/chatsend.cpp)、[`chathistory.cpp`](../client/core/service/chathistory.cpp)、[`chattransfer.cpp`](../client/core/service/chattransfer.cpp)。

### 窗口外框

主窗口首次显示前，将拖动区和窗口按钮交给 QWindowKit。Windows 的聊天标题区使用书脊色，直接接上左侧导航。最小化、最大化和关闭由 QML 绘制并注册系统角色。macOS 将原生红绿灯放在左侧导航顶部，下面用短书签隔开导航入口。侧栏和聊天页头的留白可拖动窗口，按钮和分隔条保留各自的交互。关闭到托盘和窗口几何由主窗口处理。[窗口组件](../client/qml/app/WindowHeader.qml) · [窗口适配](../client/bridge/platform/windowchrome.cpp)

登录、注册和密码重置直接使用窗口底色，表单居中。返回入口沿表单左侧固定，外观切换位于右上角。窗口高度不足时，只有表单区滚动。[认证页面布局](../client/qml/auth/AuthPage.qml)

### 时间线、搜索与未读

- [`ChatTimeline.qml`](../client/qml/chat/ChatTimeline.qml) 和 [`MessageListView.qml`](../client/qml/chat/MessageListView.qml) 负责定位、回到底部和向上加载时的滚动锚点。实时消息在底部附近可以跟随，正在翻阅较早消息时保留当前位置。
- [`MessageSearchPanel.qml`](../client/qml/chat/MessageSearchPanel.qml) 从客户端可用的历史中检索。选择结果后，聊天页定位到对应消息。普通翻页和搜索定位都需要保留列表的锚点与选中会话。
- 会话列表的未读数和时间线上的未读分界各有用途。前者表示还有多少未读消息，后者帮助用户找到本次进入时的起点。已读上报由会话服务发送，发送方根据服务端的单聊游标更新已读展示。
- 输入草稿与会话绑定。会话行可以显示草稿和预览，恢复会话时重新填入输入区。修改预览时，也要检查切换会话、清空输入和发送后的状态。
- 「不显示聊天」只移出本机的常规会话列表，保留历史和草稿。联系人里的群聊先打开群资料，点击「发消息」才进入聊天并恢复左侧会话。打开搜索结果或收到新消息也会让会话重新出现，包括重连后补回的新消息。标记未读保留隐藏状态。删除会话会另外清除本机聊天记录。
- 单聊和群聊的免打扰都可以从会话菜单或资料页修改。单聊使用本机设置，群聊以账号在群里的设置为准，服务端确认后刷新两处显示。

### 自动登录与缓存

勾选记住登录后，客户端通过 Qt `QSettings` 保存账号相关的令牌和时间戳。成功登录会刷新有效期。令牌失效、主动登出或账号注销后，客户端回到登录入口。凭据状态、网络重连和用于界面显示的个人资料应分别维护。

本地加密 SQLite 按 UID 缓存会话和历史。客户端登录时先恢复缓存，再合并服务端的补页和实时推送。关闭 `Storage/localCache` 时，客户端为各会话保留一段本次登录的消息。详见 [数据与存储](04-data-model.md)。

### 验证界面改动

变更公共组件时，以正常和窄窗口分别检查聊天、联系人和设置，再在浅色和深色主题中确认焦点、浮层边界、滚动和关闭动作。调整消息相关模型时，可用两端账号同时收发消息，覆盖正在读历史、搜索命中、有草稿和收到撤回的场景。现有 CTest 范围见 [测试与验收](14-testing.md)。

## 启动、登录与重连

| 阶段 | 代码入口 | 已完成的状态 |
| --- | --- | --- |
| 应用启动 | [main.cpp](../client/main.cpp) | 初始化应用标识、日志、服务器配置和 QML |
| 账号认证 | [authservice.cpp](../client/core/service/authservice.cpp) | 从网关响应解析 UID、令牌、聊天及资源地址 |
| 本机预展示 | [sessionservice.cpp](../client/core/service/sessionservice.cpp) · [localstore.cpp](../client/core/store/localstore.cpp) | 按 UID 打开 SQLite，恢复已有会话和联系人 |
| 聊天登录 | [tcpmgr.cpp](../client/network/tcpmgr.cpp) · `SessionService::onChatLoggedIn` | 建立网络连接，应用首批会话与申请，继续请求后续页 |
| 资源准备 | [fileservice.cpp](../client/core/service/fileservice.cpp) | 聊天会话就绪后建立资源连接并补拉需要的头像 |
| 重连 | `SessionService::scheduleReconnect` | 保留本地状态，带抖动退避，先找网关重新选路再连聊天 |
| 退出与注销 | `SessionService::logout`、`closeSession` 和账号桥接 | 结束聊天和资源连接，收起当前工作区，清除相应登录状态 |

`AutoLoginStore` 使用 `QSettings` 保存邮箱、UID、令牌和保存时间。下次启动依然通过网关续接，服务地址从当前配置和响应取得。`SessionService` 管理连接超时、心跳、重试与永久失效，QML 按它的信号更新界面。 [状态与令牌](08-status-server.md#令牌租约与世代)

## 聊天内容如何进入界面

1. `ComposerBridge` 保存当前会话的草稿和输入资源。发送动作交给 ChatService，这里生成客户端消息标识并建立待确认项。
2. `TcpMgr` 处理聊天包，回执和事件交给 `SessionService` 或对应业务服务，再按客户端标识与服务端消息号写入模型和 SQLite。
3. `ConversationModel` 处理会话排序、摘要和未读角色。草稿活动时间参与列表排序，草稿预览由会话行读取，页面文案从同一预览角色展示。
4. `MessageModel` 读取当前会话窗口。`ChatTimeline.qml` 管理视口是否跟随底部、翻页后的锚点和指定消息的定位。
5. 会话成为活跃窗口时，`ChatService` 按读到的位置上报 `4016`。列表徽标与聊天页未读分界分别服务于待处理计数和阅读定位，对端读状态由 `4018` 或同步摘要更新。

这些步骤对应 [输入桥接](../client/bridge/chat/composerbridge.cpp)、[发送逻辑](../client/core/service/chatsend.cpp)、[会话列表模型](../client/bridge/models/conversationmodel.cpp) 和 [时间线](../client/qml/chat/ChatTimeline.qml)。

### 两类分页

| 分页 | 游标与数据源 | 发生时机 |
| --- | --- | --- |
| 服务端同步 | 聊天连接的 `4005`，按消息号和变更序号分别推进 | 登录、重连、心跳摘要发现缺口、当前会话优先同步 |
| 本机视窗 | SQLite 消息号，打开时读取最近 40 条，也可围绕搜索锚点前后取页 | 切换会话、手动滚动、定位消息搜索结果 |

服务端同步队列一次处理一个历史请求，通过 `request_id` 匹配回包，将当前打开的会话优先安排。文本搜索读当前账号已有的本地 SQLite，搜索结果给出消息锚点，打开后和日常聊天用同一套视窗翻页逻辑。收到新消息时若仍在读早期内容，保留当前位置，回到底部后继续跟随。

### 资源消息在界面的阶段

发送任务绑定会话和客户端消息号，清空右侧或切换页面后仍会继续。视频先准备首帧，无法取帧或上传首帧失败时，仍可发送视频本体。文件服务收到最终确认后保存发送结果。[发送流程](../client/core/service/chatsend.cpp)

历史里遇到本机缺失的图片时，客户端按资源名自动排队补拉。视频首帧也会自动下载，视频和文件本体按点击下载。接收分片先写临时文件，最后一片完整到达后才供界面读取。撤回和退群后的再次下载权限由服务端决定。[聊天资源处理](../client/core/service/chattransfer.cpp)

## 常见改动的核对点

| 改动 | 需要同时验证 |
| --- | --- |
| 替换全局搜索或联系人搜索入口 | 宽窄窗口切换，搜索内容和结果保留，同层弹窗打开与关闭后的焦点 |
| 调整草稿和会话预览 | 当前会话列表排序，切到其他会话时保存输入，清空及发送后的摘要 |
| 调整时间线委托或列表 | 顶部补页的锚点，搜索定位，正在翻历史时收新消息，以及回到底部 |
| 新增消息类型 | 协议编号与校验、服务端落库、桥接映射、模型角色、气泡布局、搜索和转发表示 |
| 调整认证或设置 | 记住登录偏好、令牌失效、两个账号互相顶替、注销后返回登录页面 |
| 调整主题组件 | 浅色与深色、鼠标和键盘交互、窗口宽度变化、浮层覆盖和焦点恢复 |
