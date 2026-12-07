#pragma once

#include <cstdint>
#include <string>

//2xxx 连接与会话，3xxx 用户与好友，4xxx 消息，5xxx 群聊，6xxx 资源。

//客户端和服务端共享编号与帧限制。改变字段含义时也要检查回包处理和协议测试。

enum ReqId : std::uint16_t {
	//2xxx：连接、认证与保活
	ID_CHAT_LOGIN = 2001, //登陆聊天服务器
	ID_CHAT_LOGIN_RSP = 2002, //登陆聊天服务器回包
	ID_HEART_BEAT_REQ = 2003, //心跳请求
	ID_HEARTBEAT_RSP = 2004, //心跳回复
	ID_LOGOUT_REQ = 2005, //主动登出：释放租约并吊销令牌
	ID_LOGOUT_RSP = 2006, //登出结果，收到后关闭连接
	ID_NOTIFY_OFF_LINE_REQ = 2007, //通知用户下线（服务端推送）

	//3xxx：用户搜索、好友关系与资料
	ID_SEARCH_USER_REQ = 3001, //用户搜索请求
	ID_SEARCH_USER_RSP = 3002, //搜索用户回包
	ID_ADD_FRIEND_REQ = 3003, //添加好友申请
	ID_ADD_FRIEND_RSP = 3004, //申请添加好友回复
	ID_NOTIFY_ADD_FRIEND_REQ = 3005, //通知用户添加好友申请
	ID_AUTH_FRIEND_REQ = 3006, //认证好友请求
	ID_AUTH_FRIEND_RSP = 3007, //认证好友回复
	ID_NOTIFY_AUTH_FRIEND_REQ = 3008, //通知用户认证好友申请
	ID_DELETE_FRIEND_REQ = 3009, //删除好友（只删自己这一侧，不通知对方）
	ID_DELETE_FRIEND_RSP = 3010, //删除好友回包
	ID_UPDATE_FRIEND_REMARK_REQ = 3011, //修改好友备注与标签
	ID_UPDATE_FRIEND_REMARK_RSP = 3012, //备注与标签修改回包
	ID_GET_PROFILE_REQ = 3013, //按uid拉取好友最新资料
	ID_GET_PROFILE_RSP = 3014, //最新资料回包
	ID_NOTIFY_PROFILE_CHANGED = 3015, //好友资料变更推送
	ID_UPDATE_PROFILE_REQ = 3016, //修改本人资料：昵称、性别、个性签名
	ID_UPDATE_PROFILE_RSP = 3017, //修改本人资料回包
	ID_LIST_FRIENDS_REQ = 3018,
	ID_LIST_FRIENDS_RSP = 3019,

	//4xxx：单聊会话、消息、已读与撤回
	ID_CREATE_PRIVATE_CHAT_REQ = 4001, //打开单聊会话
	ID_CREATE_PRIVATE_CHAT_RSP = 4002, //返回 thread_id 与对方资料
	ID_LOAD_CHAT_THREAD_REQ = 4003, //拉会话列表
	ID_LOAD_CHAT_THREAD_RSP = 4004, //会话列表与 load_more
	ID_LOAD_CHAT_MSG_REQ = 4005, //拉会话历史消息
	ID_LOAD_CHAT_MSG_RSP = 4006, //历史消息与 load_more
	ID_TEXT_CHAT_MSG_REQ = 4007, //文本聊天信息请求
	ID_TEXT_CHAT_MSG_RSP = 4008, //文本聊天信息回复
	ID_NOTIFY_TEXT_CHAT_MSG_REQ = 4009, //通知用户文本聊天信息
	ID_IMG_CHAT_MSG_REQ = 4010, //图片聊天消息：先落库，资源随后上传
	ID_IMG_CHAT_MSG_RSP = 4011, //图片聊天消息回执
	ID_NOTIFY_IMG_CHAT_MSG_REQ = 4012, //图片上传完成通知，接收方开始下载
	ID_RESOURCE_CHAT_MSG_REQ = 4013, //视频/文件消息：先落库，资源随后上传
	ID_RESOURCE_CHAT_MSG_RSP = 4014, //视频/文件消息回执
	ID_NOTIFY_RESOURCE_CHAT_MSG_REQ = 4015, //视频/文件上传完成，接收方显示卡片
	ID_MARK_READ_REQ = 4016, //上报已读位置
	ID_MARK_READ_RSP = 4017, //已读上报回包
	ID_NOTIFY_MSG_READ = 4018, //对端已读游标通知
	ID_RECALL_MSG_REQ = 4019, //撤回自己发的消息
	ID_RECALL_MSG_RSP = 4020, //撤回回包
	ID_NOTIFY_MSG_RECALLED = 4021, //对端撤回通知

	//5xxx：群聊资料、设置与成员管理
	ID_CREATE_GROUP_REQ = 5001, //创建群聊：群名 + 勾选的好友
	ID_CREATE_GROUP_RSP = 5002, //创建结果，带回 thread_id 与群资料
	ID_GET_GROUP_INFO_REQ = 5003, //拉群资料与成员列表
	ID_GET_GROUP_INFO_RSP = 5004, //群资料、成员与我自己的群设置
	ID_UPDATE_GROUP_REQ = 5005, //改群名/公告、改我在本群的昵称、免打扰
	ID_UPDATE_GROUP_RSP = 5006, //群设置修改回包
	ID_GROUP_MEMBER_OP_REQ = 5007, //邀请、移除、设/撤管理员、退群、解散
	ID_GROUP_MEMBER_OP_RSP = 5008, //成员操作回包
	ID_NOTIFY_GROUP_CHANGED = 5009, //群资料/成员/被移出/解散的推送

	//6xxx：资源通道，另一条 TCP 连接，帧头为 2 字节 ID + 4 字节长度
	ID_UPLOAD_FILE_REQ = 6001, //通用文件分段上传
	ID_UPLOAD_FILE_RSP = 6002,
	ID_SYNC_FILE_REQ = 6003, //续传前同步服务器进度
	ID_SYNC_FILE_RSP = 6004,
	ID_DOWN_LOAD_FILE_REQ = 6005, //断点下载
	ID_DOWN_LOAD_FILE_RSP = 6006,
	ID_UPLOAD_HEAD_ICON_REQ = 6007, //头像分段上传
	ID_UPLOAD_HEAD_ICON_RSP = 6008,
};

constexpr std::uint16_t ResponseId(std::uint16_t requestId)
{
	return static_cast<std::uint16_t>(requestId + 1); //请求和应答消息号相邻，统一用这里的计算规则。
}

//读包头时先拒绝明显越界的编号，路由表再判断请求是否已注册。
inline constexpr std::uint16_t MAX_REQUEST_ID = 7000;

static_assert(ResponseId(ID_CHAT_LOGIN) == ID_CHAT_LOGIN_RSP);
static_assert(ResponseId(ID_HEART_BEAT_REQ) == ID_HEARTBEAT_RSP);
static_assert(ResponseId(ID_LOGOUT_REQ) == ID_LOGOUT_RSP);
static_assert(ResponseId(ID_SEARCH_USER_REQ) == ID_SEARCH_USER_RSP);
static_assert(ResponseId(ID_ADD_FRIEND_REQ) == ID_ADD_FRIEND_RSP);
static_assert(ResponseId(ID_AUTH_FRIEND_REQ) == ID_AUTH_FRIEND_RSP);
static_assert(ResponseId(ID_DELETE_FRIEND_REQ) == ID_DELETE_FRIEND_RSP);
static_assert(ResponseId(ID_UPDATE_FRIEND_REMARK_REQ) == ID_UPDATE_FRIEND_REMARK_RSP);
static_assert(ResponseId(ID_GET_PROFILE_REQ) == ID_GET_PROFILE_RSP);
static_assert(ResponseId(ID_UPDATE_PROFILE_REQ) == ID_UPDATE_PROFILE_RSP);
static_assert(ResponseId(ID_CREATE_PRIVATE_CHAT_REQ) == ID_CREATE_PRIVATE_CHAT_RSP);
static_assert(ResponseId(ID_LOAD_CHAT_THREAD_REQ) == ID_LOAD_CHAT_THREAD_RSP);
static_assert(ResponseId(ID_LOAD_CHAT_MSG_REQ) == ID_LOAD_CHAT_MSG_RSP);
static_assert(ResponseId(ID_TEXT_CHAT_MSG_REQ) == ID_TEXT_CHAT_MSG_RSP);
static_assert(ResponseId(ID_IMG_CHAT_MSG_REQ) == ID_IMG_CHAT_MSG_RSP);
static_assert(ResponseId(ID_RESOURCE_CHAT_MSG_REQ) == ID_RESOURCE_CHAT_MSG_RSP);
static_assert(ResponseId(ID_MARK_READ_REQ) == ID_MARK_READ_RSP);
static_assert(ResponseId(ID_RECALL_MSG_REQ) == ID_RECALL_MSG_RSP);
static_assert(ResponseId(ID_CREATE_GROUP_REQ) == ID_CREATE_GROUP_RSP);
static_assert(ResponseId(ID_GET_GROUP_INFO_REQ) == ID_GET_GROUP_INFO_RSP);
static_assert(ResponseId(ID_UPDATE_GROUP_REQ) == ID_UPDATE_GROUP_RSP);
static_assert(ResponseId(ID_GROUP_MEMBER_OP_REQ) == ID_GROUP_MEMBER_OP_RSP);
static_assert(ResponseId(ID_UPLOAD_FILE_REQ) == ID_UPLOAD_FILE_RSP);
static_assert(ResponseId(ID_SYNC_FILE_REQ) == ID_SYNC_FILE_RSP);
static_assert(ResponseId(ID_DOWN_LOAD_FILE_REQ) == ID_DOWN_LOAD_FILE_RSP);
static_assert(ResponseId(ID_UPLOAD_HEAD_ICON_REQ) == ID_UPLOAD_HEAD_ICON_RSP);
static_assert(ResponseId(ID_LIST_FRIENDS_REQ) == ID_LIST_FRIENDS_RSP);

namespace wire {
inline constexpr int messageIdBytes = 2;
inline constexpr int chatLengthBytes = 2;
inline constexpr int fileLengthBytes = 4;
inline constexpr int chatHeaderBytes = messageIdBytes + chatLengthBytes;
inline constexpr int fileHeaderBytes = messageIdBytes + fileLengthBytes;
inline constexpr int chatRequestBytes = 8 * 1024;
inline constexpr int chatResponseBytes = 65535 - chatHeaderBytes;
inline constexpr int fileChunkBytes = 64 * 1024;
inline constexpr int fileFrameBytes = 128 * 1024;
}

//会话类型：conversation.thread_type 的取值
enum class ThreadType : int {
	Private = 1,
	Group = 2,
};

//群成员角色：数字越小权限越低，判断时统一用"大于等于"比较
enum class GroupRole : int {
	Member = 0,
	Admin = 1,
	Owner = 2,
};

//消息类型：文本走气泡，图片/文件直接显示资源，系统消息在群聊里居中显示
enum class ChatMsgType : int {
	Text = 0,
	Image = 1,
	Video = 2,
	File = 3,
	System = 4,
	MergeRecord = 7, //合并转发：content 是聊天记录快照 JSON
};

//撤回窗口由服务器校验，客户端用同一时限决定是否展示操作。
inline constexpr int kRecallWindowSeconds = 120;

//业务错误码：0 成功；1xxx 通用失败；11xx 控制面与限流失败。
//业务错误码和消息编号属于不同的字段。
enum ErrorCodes {
	Success = 0,
	Error_Json = 1001, //请求体不是 JSON 对象，或字段类型不合法
	RPCFailed = 1002, //RPC、数据库或缓存执行失败
	VerifyExpired = 1003, //验证码不存在或已过期
	VerifyCodeErr = 1004, //验证码与缓存中的值不一致
	UserExist = 1005, //用户名或邮箱已被注册
	PasswdErr = 1006, //密码错误；注册场景表示两次输入不一致
	EmailNotMatch = 1007, //重置密码时用户名与邮箱不匹配
	PasswdUpFailed = 1008, //重置密码写库失败
	PasswdInvalid = 1009, //登录时邮箱与密码不匹配
	TokenInvalid = 1010, //令牌缺失、失效或与 uid 不匹配
	UidInvalid = 1011, //uid 不存在或当前连接无权操作该用户
	RecallExpired = 1012, //超过可撤回时间
	RecallDenied = 1013, //不是发送者，或消息已撤回
	NotFriend = 1014, //双方已不是好友
	GroupNotFound = 1015, //群不存在、已解散，或请求者不在群里
	GroupDenied = 1016, //当前角色没有这个操作权限
	GroupFull = 1017, //群成员已达上限
	GroupMemberExists = 1018, //被邀请的人已经在群里
	OwnsActiveGroups = 1019, //注销前需解散或转让名下所有有效群
	AccountClosed = 1020, //账号已注销
	VerifyTooFrequent = 1022, //验证码发送超过冷却或小时配额
	VerifySendFailed = 1023, //验证码已生成，但邮件投递失败
	AccountSuspended = 1024, //账号由管理员暂停使用
	ServiceUnavailable = 1101, //依赖服务暂不可用，客户端可稍后重试
	SessionFenced = 1102, //会话已被更高 epoch 的新登录顶替
	SessionExpired = 1103, //租约过期且未续租
	InstanceUnknown = 1104, //实例未注册或注册已过期
	TooManyRequests = 1105, //短时间内的请求次数超过上限
	ResponseTooLarge = 1106, //响应超过单帧上限，已回错误包而不是断开连接
};

//资源通道自有错误码：12xx 段与通用错误码、聊天消息 ID 都不重叠，
//客户端与日志里看到 12xx 就能直接定位到文件传输
enum ResourceError {
	FileNotExists = 1201, //服务器没有这次传输的记录
	FileSaveRedisFailed = 1202, //续传进度写入Redis失败
	FileWritePermissionFailed = 1203, //目标文件无法创建或写入
	FileDataInvalid = 1204, //分片数据与声明的偏移不一致
	FileNameInvalid = 1205, //文件名含路径分隔符或超长
	FileTooLarge = 1206, //文件超过上传大小上限
	FileSeqInvalid = 1207, //分片序号不连续
	FileReadPermissionFailed = 1208, //源文件无法打开或读取
	FileOffsetInvalid = 1209, //请求的偏移已超出文件范围
	FileQuotaExceeded = 1210, //用户已用空间加上本次上传会超过配额
};

inline std::string ClosedAccountName(int uid)
{
	//注销账号用 UID 生成内部标识，历史会话仍然可以区分对方。
	return "@deleted:" + std::to_string(uid);
}
