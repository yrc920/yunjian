#pragma once
//逻辑系统类, 负责处理业务逻辑
//

#include "protocol/ChatData.h"
#include "transport/CSession.h"
#include "util/Singleton.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <json/json.h>
#include <json/reader.h>
#include <json/value.h>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

//消息处理函数：会话、消息 ID 与已解析的 JSON。
//分发层统一解析请求，业务处理器直接读取 JSON。
typedef std::function<void(std::shared_ptr<CSession>, const short& msg_id, const Json::Value& root)>
    FunCallBack;

class LogicSystem : public Singleton<LogicSystem>
{
	friend class Singleton<LogicSystem>; //允许Singleton类访问LogicSystem的私有成员
public:
	~LogicSystem(); //使基类析构时可以访问派生类的析构函数
	void Stop(); //由主线程停服，在 Redis 与 io_context 销毁前结束业务线程
	//队列深度：运维指标，业务队列持续增长说明处理跟不上
	std::pair<std::size_t, std::size_t> QueueDepth();
	void PostMessage(
	    std::shared_ptr<LogicNode> msg); //将消息节点添加到消息队列中，供逻辑处理线程处理
	//开始接收客户端前，登记可供业务线程查询的服务器实例。
	void SetServer(std::shared_ptr<CServer> pserver);
	//资料变更后推给在线好友: 改资料成功后由逻辑层调用, 换头像时经 gRPC 从资源服务器触发
	void NotifyFriendsProfileChanged(int uid);
	//群事件广播：本实例成员直接投递，其他实例按路由查询结果聚合后走一次 gRPC。
	//except_uid 用于跳过发送者；notify_id 是客户端协议号(4009/4012/4015/4021/5009)
	void BroadcastGroupEvent(long long thread_id, const std::vector<int>& members, int except_uid,
	    const Json::Value& payload, int notify_id);

private:
	LogicSystem();
	//每个分片一个消费线程：按会话哈希分片，同一连接的消息仍然严格串行
	void DealMsg(std::size_t shard);
	void RegisterCallBacks(); //注册消息处理函数
	//登录处理函数, 处理用户登录请求，验证用户身份并返回登录结果
	void LoginHandler(std::shared_ptr<CSession>, const short& msg_id, const Json::Value& root);
	//搜索用户信息处理函数，处理用户搜索请求并返回搜索结果
	void SearchInfo(std::shared_ptr<CSession>, const short& msg_id, const Json::Value& root);
	//申请添加好友处理函数，处理用户申请添加好友的请求并返回处理结果
	void AddFriendApply(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//同意好友申请: 建立双向好友关系, 建会话并写入两条欢迎消息
	void AuthFriendApply(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//文本消息: 先落库再回执, 对方在线时实时投递
	void DealChatTextMsg(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//图片消息: 先落库占位, 回执后客户端再把资源上传到 ResourceServer
	void DealChatImgMsg(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//视频/文件消息: 落库时写入文件名、大小与视频首帧资源, 资源随后上传
	void DealResourceChatMsg(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//打开单聊会话: 按需创建 thread 并返回对方资料
	void CreatePrivateChat(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//按 thread_id 游标分页拉会话列表
	void LoadChatThreads(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//按 message_id 游标分页拉会话历史
	void LoadChatMessages(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//心跳处理函数，处理用户心跳请求并返回心跳响应
	void HeartBeatHandler(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//修改本人资料: 昵称、性别、个性签名, 成功后同步刷新资料缓存
	void UpdateProfile(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//修改自己给好友设的备注与标签, 只写自己这一侧的关系行
	void UpdateFriendRemark(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//按 uid 取好友最新资料, 供聊天标题与资料页刷新昵称和个性签名
	void GetProfile(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//更新当前会话的已读游标。单聊还要通知对端。
	void MarkMessagesRead(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//撤回自己发的消息：2 分钟内有效，成功后通知对方把气泡换成"撤回了一条消息"
	void RecallMessage(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//会话事件分发：event 1 已读 / 2 撤回；本实例直投，跨实例走 gRPC
	void PushChatEvent(
	    int from_uid, int to_uid, long long thread_id, long long message_id, int event);
	//两个事件的实际投递实现，只在投递线程中执行
	void PushChatEventNow(
	    int from_uid, int to_uid, long long thread_id, long long message_id, int event);
	//把群通知分成本机投递与按实例聚合的 RPC。
	void BroadcastGroupEventNow(long long thread_id, const std::vector<int>& members,
	    int except_uid, const Json::Value& payload, int notify_id);
	//删除好友：只删自己这一侧的关系，不通知对方，会话与历史保留
	void DeleteFriend(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//创建群聊：群名 + 勾选的好友，创建者成为群主
	void CreateGroup(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//拉群资料与成员，同时带回我的角色、群昵称与免打扰
	void GetGroupInfo(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//改群名/群公告、改我在本群的昵称、切换免打扰
	void UpdateGroup(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//群成员操作：邀请、移除、设/撤管理员、退群、解散
	void GroupMemberOp(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//主动登出：释放租约并吊销令牌，随后关闭连接
	void LogoutHandler(
	    std::shared_ptr<CSession> session, const short& msg_id, const Json::Value& root);
	//群资料或成员变化后推送 5009：event 为 info/members/removed/dismissed
	void PushGroupChanged(long long thread_id, const std::vector<int>& members, int except_uid,
	    const std::string& event, const Json::Value& detail);
	int ThreadTypeOf(long long thread_id); //按会话 ID 查询类型，查不到时按单聊处理。
	//把一条已落库的消息组装成客户端通知里的字段，文本/图片/视频文件共用
	Json::Value BuildMessageItem(const ChatMessageInfo& message, int status);
	//会话行统一序列化：登录首屏与 4004 分页共用，避免两处字段不一致
	Json::Value BuildThreadItem(const ChatThreadInfo& thread) const;

	bool isPureDigit(const std::string& str); //判断字符串是否纯数字
	//获取好友申请信息列表
	bool GetFriendApplyInfo(int to_uid, std::vector<std::shared_ptr<ApplyInfo>>& list);
	//按 UID 游标分页返回当前用户的好友。
	void ListFriends(std::shared_ptr<CSession> session, const short&, const Json::Value& root);

	//逻辑线程数：4 个分片足以覆盖几千并发，又不至于让会话热点行争用过度。
	//分片键是会话ID，保证同一连接的消息按到达顺序处理
	static constexpr std::size_t kLogicShards = 4;
	std::vector<std::thread> _workers; //每个分片各自运行一条消费线程。
	//同一连接的请求按到达顺序进入固定队列。
	std::array<std::queue<std::shared_ptr<LogicNode>>, kLogicShards> _msg_ques;
	std::array<std::mutex, kLogicShards> _mutexes; //接入线程与消费线程共同访问队列时使用。
	std::array<std::condition_variable, kLogicShards> _consumes; //队列从空变为非空时唤醒对应分片。
	std::atomic<bool> _b_stop; //停服标志，所有分片共享

	//同一 uid 的登录必须串行：分片后两个并发登录可能各自拿到租约，
	//低 epoch 的请求如果后写 UserMgr，会把新会话的映射覆盖掉。
	//按 uid 取 64 条互斥锁，不同用户之间没有竞争
	std::array<std::mutex, 64> _login_locks;
	std::mutex& LoginLock(int uid)
	{
		//同一 UID 总是进入同一条带锁，不同用户仍可并行登录。
		return _login_locks[static_cast<std::size_t>(uid) % _login_locks.size()];
	}

	//跨实例投递线程：对端实例不可达时 gRPC 要等到截止时间，
	//消息已落库，不能让它占住业务线程
	void PostDeliveryTask(std::function<void()> task);
	void DeliveryLoop();
	static constexpr std::size_t kDeliveryQueueMax = 5000; //积压上限，超出只丢实时投递
	std::thread _delivery_thread; //独立处理跨实例网络调用，避免卡住业务消费。
	std::deque<std::function<void()>> _delivery_queue; //已写库消息衍生出的待投递任务。
	std::mutex _delivery_mutex; //保护实时投递队列以及停止状态。
	std::condition_variable _delivery_cv; //有任务或开始停服时唤醒投递线程。
	bool _delivery_stop; //置位后不接受新的实时投递任务。

	//消息ID到处理函数的映射表，用于根据消息ID分发消息到对应的处理函数
	std::map<short, FunCallBack> _fun_callbacks;
	std::shared_ptr<CServer>
	    _p_server; //CServer对象的智能指针，用于在逻辑处理过程中访问服务器相关功能
};
